#include "blackbox_interface.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "blackbox_storage.h"

static const char *TAG = "bb_interface";

#define BB_WIFI_SSID                "BlackBox_ESP32S3"
#define BB_WIFI_PASS                "blackbox123"
#define BB_WIFI_MAX_CONN            2
#define BB_HTTPD_STACK_SIZE         8192
#define BB_UI_TASK_STACK_SIZE       4096
#define BB_UI_TASK_PRIO             2
#define BB_UI_TASK_CORE             0
#define BB_UI_PERIOD_MS             500U
#define BB_DOWNLOAD_CHUNK_BYTES     1024
#define BB_LIST_MAX_FILES           32
#define BB_OLED_PAGES               4U
#define BB_OLED_COLS                128U
#define BB_OLED_MAX_ERR_STREAK      5U

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_netif_t *s_ap_netif = NULL;
static httpd_handle_t s_httpd = NULL;
static TaskHandle_t s_ui_task = NULL;
static bool s_initialized = false;
static bool s_started = false;

/* Static HTTP buffers (single-threaded httpd; avoids >256 B stack arrays). */
static char s_http_buf[384];
static char s_http_files[BB_LIST_MAX_FILES][BB_STORAGE_MAX_FILENAME_LEN];
static char s_http_chunk[BB_DOWNLOAD_CHUNK_BYTES];

/* Optional 128x32 SSD1306 OLED state (static buffers, no >256 B stack arrays) */
static i2c_port_t s_oled_port = I2C_NUM_1;
static gpio_num_t s_oled_sda = GPIO_NUM_NC;
static gpio_num_t s_oled_scl = GPIO_NUM_NC;
static uint8_t s_oled_addr = 0x3CU;
static i2c_master_bus_handle_t s_oled_bus = NULL;
static i2c_master_dev_handle_t s_oled_dev = NULL;
static bool s_oled_ready = false;
static uint8_t s_oled_err_streak = 0U;
static uint8_t s_oled_fb[BB_OLED_PAGES][BB_OLED_COLS];
static uint8_t s_oled_pkt[1U + BB_OLED_COLS];

static bb_interface_status_t s_status = {
    .state = BB_STATE_BOOT,
    .imu_i2c_ok = false,
    .imu_spi_ok = false,
    .sd_ok = false,
    .event_count = 0,
    .ap_active = false,
    .connected_clients = 0
};

static const char *state_to_str(bb_sys_state_t st)
{
    switch (st) {
        case BB_STATE_BOOT:      return "BOOT";
        case BB_STATE_IDLE:      return "IDLE";
        case BB_STATE_RECORDING: return "RECORDING";
        case BB_STATE_FAULT:     return "FAULT";
        default:                 return "UNKNOWN";
    }
}

/* =========================================================================
 * Wi-Fi SoftAP Event Handler
 * ========================================================================= */
static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base != WIFI_EVENT) {
        return;
    }

    taskENTER_CRITICAL(&s_lock);
    if (event_id == WIFI_EVENT_AP_START) {
        s_status.ap_active = true;
    } else if (event_id == WIFI_EVENT_AP_STOP) {
        s_status.ap_active = false;
        s_status.connected_clients = 0;
    } else if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        s_status.connected_clients++;
    } else if (event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        if (s_status.connected_clients > 0U) {
            s_status.connected_clients--;
        }
    }
    taskEXIT_CRITICAL(&s_lock);
}

/* =========================================================================
 * HTTP Server Handlers (GET / and GET /download?f=E<7-HEX>.CSV)
 * ========================================================================= */
static esp_err_t root_get_handler(httpd_req_t *req)
{
    bb_interface_status_t snap = bb_interface_get_status();
    bb_storage_status_t sd_st = bb_storage_get_status();
    size_t count = 0U;

    httpd_resp_set_type(req, "text/html");

    int n = snprintf(s_http_buf, sizeof(s_http_buf),
                     "<!DOCTYPE html><html><head><meta charset='utf-8'>"
                     "<title>Motion Black Box</title></head><body>"
                     "<h2>ESP32-S3 Motion Event Black Box</h2>"
                     "<p><b>State:</b> %s | <b>Storage:</b> %s</p>"
                     "<p><b>MPU6050 (I2C):</b> %s | <b>BMI160 (SPI):</b> %s</p>"
                     "<p><b>Events:</b> %lu | <b>Clients:</b> %u</p>"
                     "<h3>Finalized Event Logs</h3><ul>",
                     state_to_str(snap.state),
                     bb_storage_status_to_str(sd_st),
                     snap.imu_i2c_ok ? "OK" : "ERR",
                     snap.imu_spi_ok ? "OK" : "ERR",
                     (unsigned long)snap.event_count,
                     (unsigned)snap.connected_clients);
    if (n < 0 || httpd_resp_send_chunk(req, s_http_buf, (ssize_t)((size_t)n < sizeof(s_http_buf) ? (size_t)n : sizeof(s_http_buf) - 1U)) != ESP_OK) {
        return ESP_FAIL;
    }

    esp_err_t list_err = bb_storage_list_completed_events(s_http_files, BB_LIST_MAX_FILES, &count);
    if (list_err != ESP_OK) {
        if (httpd_resp_sendstr_chunk(req, "<li>Storage not mounted</li>") != ESP_OK) {
            return ESP_FAIL;
        }
    } else if (count == 0U) {
        if (httpd_resp_sendstr_chunk(req, "<li>No completed events yet</li>") != ESP_OK) {
            return ESP_FAIL;
        }
    } else {
        for (size_t i = 0U; i < count; i++) {
            int ln = snprintf(s_http_buf, sizeof(s_http_buf),
                              "<li><a href='/download?f=%s'>%s</a></li>",
                              s_http_files[i], s_http_files[i]);
            if (ln > 0) {
                size_t send_len = ((size_t)ln < sizeof(s_http_buf)) ? (size_t)ln : (sizeof(s_http_buf) - 1U);
                if (httpd_resp_send_chunk(req, s_http_buf, (ssize_t)send_len) != ESP_OK) {
                    return ESP_FAIL;
                }
            }
        }
    }

    if (httpd_resp_sendstr_chunk(req, "</ul></body></html>") != ESP_OK) {
        return ESP_FAIL;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t download_get_handler(httpd_req_t *req)
{
    char query[64];
    char filename[BB_STORAGE_MAX_FILENAME_LEN];
    char disp[64];
    bb_storage_event_reader_t *reader = NULL;
    esp_err_t err;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "f", filename, sizeof(filename)) != ESP_OK ||
        !bb_storage_is_completed_event_filename(filename)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid event filename");
    }

    err = bb_storage_open_completed_event(filename, &reader, NULL);
    if (err == ESP_ERR_NOT_FOUND) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Event file not found");
    }
    if (err == ESP_ERR_NO_MEM || err == ESP_ERR_INVALID_STATE) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Storage busy or unmounted");
    }
    if (err != ESP_OK || reader == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to open event file");
    }

    (void)snprintf(disp, sizeof(disp), "attachment; filename=\"%.15s\"", filename);
    httpd_resp_set_type(req, "text/csv");
    httpd_resp_set_hdr(req, "Content-Disposition", disp);

    esp_err_t send_err = ESP_OK;
    while (true) {
        size_t bytes_read = 0U;
        err = bb_storage_read_event_chunk(reader, s_http_chunk, sizeof(s_http_chunk), &bytes_read);
        if (err != ESP_OK) {
            send_err = ESP_FAIL;
            break;
        }
        if (bytes_read == 0U) {
            break;
        }
        if (httpd_resp_send_chunk(req, s_http_chunk, (ssize_t)bytes_read) != ESP_OK) {
            send_err = ESP_FAIL;
            break;
        }
    }

    /* Always release reader lease on every exit path (including mid-download disconnect). */
    (void)bb_storage_close_event_reader(reader);

    if (send_err != ESP_OK) {
        /* Do not send zero-length EOF chunk on error; close connection so client sees truncation. */
        return ESP_FAIL;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t start_http_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.core_id = BB_UI_TASK_CORE;
    config.stack_size = BB_HTTPD_STACK_SIZE;
    config.max_uri_handlers = 4;
    config.lru_purge_enable = true;

    esp_err_t err = httpd_start(&s_httpd, &config);
    if (err != ESP_OK) {
        return err;
    }

    static const httpd_uri_t root_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = root_get_handler,
        .user_ctx = NULL
    };
    static const httpd_uri_t download_uri = {
        .uri = "/download",
        .method = HTTP_GET,
        .handler = download_get_handler,
        .user_ctx = NULL
    };

    err = httpd_register_uri_handler(s_httpd, &root_uri);
    if (err == ESP_OK) {
        err = httpd_register_uri_handler(s_httpd, &download_uri);
    }
    if (err != ESP_OK) {
        (void)httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    return err;
}

/* =========================================================================
 * 128x32 SSD1306 OLED Driver (Direct i2c_master, Static Framebuffer)
 * ========================================================================= */
static const uint8_t *oled_glyph_5x7(char c)
{
    static const uint8_t G_SPACE[5] = {0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t G_COLON[5] = {0x00, 0x36, 0x36, 0x00, 0x00};
    static const uint8_t G_DOT[5]   = {0x00, 0x60, 0x60, 0x00, 0x00};
    static const uint8_t G_DIGITS[10][5] = {
        {0x3E, 0x51, 0x49, 0x45, 0x3E}, {0x00, 0x42, 0x7F, 0x40, 0x00},
        {0x42, 0x61, 0x51, 0x49, 0x46}, {0x21, 0x41, 0x45, 0x4B, 0x31},
        {0x18, 0x14, 0x12, 0x7F, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
        {0x3C, 0x4A, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03},
        {0x36, 0x49, 0x49, 0x49, 0x36}, {0x06, 0x49, 0x49, 0x29, 0x1E},
    };
    static const uint8_t G_ALPHA[26][5] = {
        {0x7E, 0x11, 0x11, 0x11, 0x7E}, {0x7F, 0x49, 0x49, 0x49, 0x36},
        {0x3E, 0x41, 0x41, 0x41, 0x22}, {0x7F, 0x41, 0x41, 0x22, 0x1C},
        {0x7F, 0x49, 0x49, 0x49, 0x41}, {0x7F, 0x09, 0x09, 0x09, 0x01},
        {0x3E, 0x41, 0x49, 0x49, 0x7A}, {0x7F, 0x08, 0x08, 0x08, 0x7F},
        {0x00, 0x41, 0x7F, 0x41, 0x00}, {0x20, 0x40, 0x41, 0x3F, 0x01},
        {0x7F, 0x08, 0x14, 0x22, 0x41}, {0x7F, 0x40, 0x40, 0x40, 0x40},
        {0x7F, 0x02, 0x0C, 0x02, 0x7F}, {0x7F, 0x04, 0x08, 0x10, 0x7F},
        {0x3E, 0x41, 0x41, 0x41, 0x3E}, {0x7F, 0x09, 0x09, 0x09, 0x06},
        {0x3E, 0x41, 0x51, 0x21, 0x5E}, {0x7F, 0x09, 0x19, 0x29, 0x46},
        {0x46, 0x49, 0x49, 0x49, 0x31}, {0x01, 0x01, 0x7F, 0x01, 0x01},
        {0x3F, 0x40, 0x40, 0x40, 0x3F}, {0x1F, 0x20, 0x40, 0x20, 0x1F},
        {0x3F, 0x40, 0x38, 0x40, 0x3F}, {0x63, 0x14, 0x08, 0x14, 0x63},
        {0x07, 0x08, 0x70, 0x08, 0x07}, {0x61, 0x51, 0x49, 0x45, 0x43},
    };

    if (c >= '0' && c <= '9') {
        return G_DIGITS[c - '0'];
    }
    if (c >= 'A' && c <= 'Z') {
        return G_ALPHA[c - 'A'];
    }
    if (c >= 'a' && c <= 'z') {
        return G_ALPHA[c - 'a'];
    }
    switch (c) {
        case ':': return G_COLON;
        case '.': return G_DOT;
        default:  return G_SPACE;
    }
}

static void oled_draw_line(uint8_t page, const char *str)
{
    if (page >= BB_OLED_PAGES || str == NULL) {
        return;
    }
    memset(s_oled_fb[page], 0, BB_OLED_COLS);
    size_t col = 0U;
    for (size_t i = 0U; str[i] != '\0' && (col + 6U) <= BB_OLED_COLS; i++) {
        memcpy(&s_oled_fb[page][col], oled_glyph_5x7(str[i]), 5U);
        col += 6U;
    }
}

static esp_err_t oled_write_cmds(const uint8_t *cmds, size_t len)
{
    uint8_t buf[32];
    if (s_oled_dev == NULL || (len + 1U) > sizeof(buf)) {
        return ESP_ERR_INVALID_ARG;
    }
    buf[0] = 0x00U;
    memcpy(&buf[1], cmds, len);
    return i2c_master_transmit(s_oled_dev, buf, len + 1U, 30);
}

static esp_err_t oled_flush(void)
{
    if (!s_oled_ready || s_oled_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    for (uint8_t page = 0U; page < BB_OLED_PAGES; page++) {
        const uint8_t set_pos[3] = { (uint8_t)(0xB0U | page), 0x00U, 0x10U };
        esp_err_t err = oled_write_cmds(set_pos, sizeof(set_pos));
        if (err != ESP_OK) {
            return err;
        }
        s_oled_pkt[0] = 0x40U;
        memcpy(&s_oled_pkt[1], s_oled_fb[page], BB_OLED_COLS);
        err = i2c_master_transmit(s_oled_dev, s_oled_pkt, sizeof(s_oled_pkt), 30);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static void oled_init_optional(void)
{
    if (s_oled_sda == GPIO_NUM_NC || s_oled_scl == GPIO_NUM_NC) {
        return;
    }
    if (!GPIO_IS_VALID_OUTPUT_GPIO(s_oled_sda) || !GPIO_IS_VALID_OUTPUT_GPIO(s_oled_scl)) {
        ESP_LOGW(TAG, "Invalid OLED I2C pins (%d, %d) — OLED disabled", (int)s_oled_sda, (int)s_oled_scl);
        return;
    }

    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = s_oled_port,
        .sda_io_num = s_oled_sda,
        .scl_io_num = s_oled_scl,
        .glitch_ignore_cnt = 7,
        .flags = { .enable_internal_pullup = true },
    };
    if (i2c_new_master_bus(&bus_cfg, &s_oled_bus) != ESP_OK) {
        ESP_LOGW(TAG, "OLED I2C bus init failed — continuing without OLED");
        return;
    }

    if (i2c_master_probe(s_oled_bus, s_oled_addr, 20) != ESP_OK) {
        ESP_LOGW(TAG, "OLED not detected at 0x%02X — continuing without OLED", s_oled_addr);
        (void)i2c_del_master_bus(s_oled_bus);
        s_oled_bus = NULL;
        return;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = s_oled_addr,
        .scl_speed_hz = 100000,
    };
    if (i2c_master_bus_add_device(s_oled_bus, &dev_cfg, &s_oled_dev) != ESP_OK) {
        (void)i2c_del_master_bus(s_oled_bus);
        s_oled_bus = NULL;
        return;
    }

    static const uint8_t init_seq[] = {
        0xAE, 0xD5, 0x80, 0xA8, 0x1F, 0xD3, 0x00, 0x40,
        0x8D, 0x14, 0x20, 0x02, 0xA1, 0xC8, 0xDA, 0x02,
        0x81, 0x8F, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6, 0x2E, 0xAF
    };
    if (oled_write_cmds(init_seq, sizeof(init_seq)) != ESP_OK) {
        (void)i2c_master_bus_rm_device(s_oled_dev);
        (void)i2c_del_master_bus(s_oled_bus);
        s_oled_dev = NULL;
        s_oled_bus = NULL;
        return;
    }

    s_oled_ready = true;
    s_oled_err_streak = 0U;
    memset(s_oled_fb, 0, sizeof(s_oled_fb));
    oled_draw_line(0U, "BLACKBOX S3");
    oled_draw_line(1U, "BOOTING...");
    if (oled_flush() != ESP_OK) {
        ESP_LOGW(TAG, "Initial OLED flush failed");
    }
    ESP_LOGI(TAG, "OLED 128x32 ready (I2C%d addr=0x%02X)", (int)s_oled_port, s_oled_addr);
}

/* =========================================================================
 * Local Status Display (2 Hz 128x32 SSD1306 OLED Task)
 * ========================================================================= */
static void update_local_ui(const bb_interface_status_t *snap, bool blink_toggle)
{
    if (s_oled_ready) {
        char line[24];
        bool sd_ready = snap->sd_ok && (bb_storage_get_status() == BB_STORAGE_STATUS_READY);
        snprintf(line, sizeof(line), "STATE:%s%s",
                 state_to_str(snap->state),
                 (snap->state == BB_STATE_RECORDING && blink_toggle) ? " ." : "");
        oled_draw_line(0U, line);

        snprintf(line, sizeof(line), "SD:%s M:%s B:%s",
                 sd_ready ? "OK" : "ER",
                 snap->imu_i2c_ok ? "OK" : "ER",
                 snap->imu_spi_ok ? "OK" : "ER");
        oled_draw_line(1U, line);

        snprintf(line, sizeof(line), "EVT:%lu CLI:%u",
                 (unsigned long)snap->event_count,
                 (unsigned)snap->connected_clients);
        oled_draw_line(2U, line);

        oled_draw_line(3U, snap->ap_active ? "AP:192.168.4.1" : "AP:STARTING");
        esp_err_t oled_err = oled_flush();
        if (oled_err != ESP_OK) {
            s_oled_err_streak++;
            if (s_oled_err_streak == 1U) {
                ESP_LOGW(TAG, "OLED flush failed (%s)", esp_err_to_name(oled_err));
            } else if (s_oled_err_streak >= BB_OLED_MAX_ERR_STREAK) {
                ESP_LOGW(TAG, "OLED disconnected after %u errors — disabling OLED updates",
                         (unsigned)s_oled_err_streak);
                s_oled_ready = false;
            }
        } else {
            s_oled_err_streak = 0U;
        }
    }
}

static void interface_ui_task(void *pvParameters)
{
    (void)pvParameters;
    TickType_t last_wake = xTaskGetTickCount();
    bool blink = false;

    while (true) {
        bb_interface_status_t snap = bb_interface_get_status();
        update_local_ui(&snap, blink);
        blink = !blink;
        if (xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(BB_UI_PERIOD_MS)) == pdFALSE) {
            last_wake = xTaskGetTickCount();
        }
    }
}

/* =========================================================================
 * Public API
 * ========================================================================= */
void bb_interface_set_oled_i2c(i2c_port_t i2c_port, gpio_num_t sda_io, gpio_num_t scl_io, uint8_t addr)
{
    if (s_initialized) {
        return;
    }
    s_oled_port = i2c_port;
    s_oled_sda = sda_io;
    s_oled_scl = scl_io;
    s_oled_addr = addr;
}

uint32_t bb_interface_get_ui_stack_hwm_bytes(void)
{
    if (s_ui_task == NULL) {
        return 0U;
    }
    return (uint32_t)uxTaskGetStackHighWaterMark(s_ui_task) * (uint32_t)sizeof(StackType_t);
}

esp_err_t bb_interface_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    oled_init_optional();

    /* Safely tolerate pre-initialized netif and default event loop. */
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init failed (%s)", esp_err_to_name(err));
        return err;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed (%s)", esp_err_to_name(err));
        return err;
    }

    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (s_ap_netif == NULL) {
        ESP_LOGE(TAG, "esp_netif_create_default_wifi_ap failed");
        return ESP_FAIL;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = false;
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed (%s)", esp_err_to_name(err));
        esp_netif_destroy_default_wifi(s_ap_netif);
        s_ap_netif = NULL;
        return err;
    }

    err = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi event handler register failed (%s)", esp_err_to_name(err));
        (void)esp_wifi_deinit();
        esp_netif_destroy_default_wifi(s_ap_netif);
        s_ap_netif = NULL;
        return err;
    }

    s_initialized = true;
    return ESP_OK;
}

esp_err_t bb_interface_start(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_started) {
        return ESP_OK;
    }

    wifi_config_t wifi_config = {
        .ap = {
            .ssid = BB_WIFI_SSID,
            .ssid_len = 0,
            .channel = 1,
            .password = BB_WIFI_PASS,
            .max_connection = BB_WIFI_MAX_CONN,
            .authmode = WIFI_AUTH_WPA2_PSK,
        },
    };

    esp_err_t err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) {
        err = esp_wifi_set_mode(WIFI_MODE_AP);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_AP, &wifi_config);
    }
    if (err == ESP_OK) {
        err = esp_wifi_start();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SoftAP start failed (%s)", esp_err_to_name(err));
        return err;
    }

    err = start_http_server();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server start failed (%s)", esp_err_to_name(err));
        (void)esp_wifi_stop();
        return err;
    }

    BaseType_t res = xTaskCreatePinnedToCore(
        interface_ui_task,
        "ui_oled_task",
        BB_UI_TASK_STACK_SIZE,
        NULL,
        BB_UI_TASK_PRIO,
        &s_ui_task,
        BB_UI_TASK_CORE
    );
    if (res != pdPASS) {
        (void)httpd_stop(s_httpd);
        s_httpd = NULL;
        (void)esp_wifi_stop();
        return ESP_ERR_NO_MEM;
    }

    s_started = true;
    ESP_LOGI(TAG, "SoftAP '%s' and HTTP portal started (httpd stack=%d B)",
             BB_WIFI_SSID, BB_HTTPD_STACK_SIZE);
    return ESP_OK;
}

void bb_interface_update_status(const bb_interface_status_t *new_status)
{
    if (new_status == NULL) {
        return;
    }
    taskENTER_CRITICAL(&s_lock);
    s_status.state = new_status->state;
    s_status.imu_i2c_ok = new_status->imu_i2c_ok;
    s_status.imu_spi_ok = new_status->imu_spi_ok;
    s_status.sd_ok = new_status->sd_ok;
    s_status.event_count = new_status->event_count;
    taskEXIT_CRITICAL(&s_lock);
}

bb_interface_status_t bb_interface_get_status(void)
{
    bb_interface_status_t copy;
    taskENTER_CRITICAL(&s_lock);
    copy = s_status;
    taskEXIT_CRITICAL(&s_lock);
    return copy;
}
