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
#define BB_DOWNLOAD_CHUNK_BYTES     1024
#define BB_LIST_MAX_FILES           32

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_netif_t *s_ap_netif = NULL;
static httpd_handle_t s_httpd = NULL;
static bool s_initialized = false;
static bool s_started = false;
static gpio_num_t s_led_gpio = GPIO_NUM_NC;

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
    char buf[384];
    char files[BB_LIST_MAX_FILES][BB_STORAGE_MAX_FILENAME_LEN];
    size_t count = 0U;

    httpd_resp_set_type(req, "text/html");

    int n = snprintf(buf, sizeof(buf),
                     "<!DOCTYPE html><html><head><meta charset='utf-8'>"
                     "<title>Motion Black Box</title></head><body>"
                     "<h2>ESP32-S3 Motion Event Black Box</h2>"
                     "<p><b>State:</b> %s | <b>Storage:</b> %s</p>"
                     "<p><b>MPU6050 (I2C):</b> %s | <b>ADXL345 (SPI):</b> %s</p>"
                     "<p><b>Events:</b> %lu | <b>Clients:</b> %u</p>"
                     "<h3>Finalized Event Logs</h3><ul>",
                     state_to_str(snap.state),
                     bb_storage_status_to_str(sd_st),
                     snap.imu_i2c_ok ? "OK" : "ERR",
                     snap.imu_spi_ok ? "OK" : "ERR",
                     (unsigned long)snap.event_count,
                     (unsigned)snap.connected_clients);
    if (n < 0 || httpd_resp_send_chunk(req, buf, (ssize_t)((size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1U)) != ESP_OK) {
        return ESP_FAIL;
    }

    esp_err_t list_err = bb_storage_list_completed_events(files, BB_LIST_MAX_FILES, &count);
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
            int ln = snprintf(buf, sizeof(buf),
                              "<li><a href='/download?f=%s'>%s</a></li>",
                              files[i], files[i]);
            if (ln > 0) {
                size_t send_len = ((size_t)ln < sizeof(buf)) ? (size_t)ln : (sizeof(buf) - 1U);
                if (httpd_resp_send_chunk(req, buf, (ssize_t)send_len) != ESP_OK) {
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
    char chunk[BB_DOWNLOAD_CHUNK_BYTES];
    bb_storage_event_reader_t *reader = NULL;
    uint64_t file_size = 0ULL;
    esp_err_t err;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "f", filename, sizeof(filename)) != ESP_OK ||
        !bb_storage_is_completed_event_filename(filename)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid event filename");
    }

    err = bb_storage_open_completed_event(filename, &reader, &file_size);
    if (err == ESP_ERR_NOT_FOUND) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Event file not found");
    }
    if (err == ESP_ERR_NO_MEM || err == ESP_ERR_INVALID_STATE) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Storage busy or unmounted");
    }
    if (err != ESP_OK || reader == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to open event file");
    }

    (void)file_size;
    (void)snprintf(disp, sizeof(disp), "attachment; filename=\"%.15s\"", filename);
    httpd_resp_set_type(req, "text/csv");
    httpd_resp_set_hdr(req, "Content-Disposition", disp);

    esp_err_t send_err = ESP_OK;
    while (true) {
        size_t bytes_read = 0U;
        err = bb_storage_read_event_chunk(reader, chunk, sizeof(chunk), &bytes_read);
        if (err != ESP_OK) {
            send_err = ESP_FAIL;
            break;
        }
        if (bytes_read == 0U) {
            break;
        }
        if (httpd_resp_send_chunk(req, chunk, (ssize_t)bytes_read) != ESP_OK) {
            send_err = ESP_FAIL;
            break;
        }
    }

    /* Always release reader lease on every exit path (including mid-download disconnect). */
    (void)bb_storage_close_event_reader(reader);

    if (send_err != ESP_OK) {
        (void)httpd_resp_send_chunk(req, NULL, 0);
        return ESP_FAIL;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t start_http_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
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
 * Local Status Indicator (LED + Optional Compile-Time Gated OLED Hook)
 * ========================================================================= */
static void update_local_ui(const bb_interface_status_t *snap, bool blink_toggle)
{
    if (s_led_gpio != GPIO_NUM_NC && GPIO_IS_VALID_OUTPUT_GPIO(s_led_gpio)) {
        int led_level = 0;
        if (snap->state == BB_STATE_RECORDING) {
            led_level = 1;
        } else if (snap->state == BB_STATE_IDLE || snap->state == BB_STATE_FAULT) {
            led_level = blink_toggle ? 1 : 0;
        }
        (void)gpio_set_level(s_led_gpio, led_level);
    }

#if defined(BB_ENABLE_OLED) && BB_ENABLE_OLED
    /*
     * Optional SSD1306 OLED path (I2C_NUM_1 preferred to isolate from 100 Hz MPU6050).
     * Disabled by default until physical OLED hardware is confirmed.
     */
#endif
}

static void interface_ui_task(void *pvParameters)
{
    (void)pvParameters;
    bool blink = false;

    while (true) {
        bb_interface_status_t snap = bb_interface_get_status();
        update_local_ui(&snap, blink);
        blink = !blink;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/* =========================================================================
 * Public API
 * ========================================================================= */
void bb_interface_set_led_gpio(gpio_num_t led_gpio)
{
    s_led_gpio = led_gpio;
}

esp_err_t bb_interface_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    if (s_led_gpio != GPIO_NUM_NC) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(s_led_gpio)) {
            ESP_LOGE(TAG, "Invalid LED GPIO: %d", (int)s_led_gpio);
            return ESP_ERR_INVALID_ARG;
        }
        (void)gpio_reset_pin(s_led_gpio);
        esp_err_t gpio_err = gpio_set_direction(s_led_gpio, GPIO_MODE_OUTPUT);
        if (gpio_err != ESP_OK) {
            return gpio_err;
        }
        (void)gpio_set_level(s_led_gpio, 0);
    }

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
        return err;
    }

    err = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi event handler register failed (%s)", esp_err_to_name(err));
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
        return err;
    }

    BaseType_t res = xTaskCreatePinnedToCore(
        interface_ui_task,
        "ui_task",
        BB_UI_TASK_STACK_SIZE,
        NULL,
        BB_UI_TASK_PRIO,
        NULL,
        BB_UI_TASK_CORE
    );
    if (res != pdPASS) {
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
