#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "board_config.h"
#include "blackbox_imu_i2c.h"
#include "blackbox_imu_spi.h"
#include "blackbox_storage.h"

static const char *TAG = "hw_test";

/* Minimal 128x32 SSD1306 static buffers (no >256B stack arrays per esp32-dev rules) */
#define OLED_PAGES 4U
#define OLED_COLS  128U

static i2c_master_bus_handle_t s_oled_bus = NULL;
static i2c_master_dev_handle_t s_oled_dev = NULL;
static uint8_t s_fb[OLED_PAGES][OLED_COLS];
static uint8_t s_oled_pkt[1U + OLED_COLS];

static const uint8_t *glyph_5x7(char c)
{
    static const uint8_t G_SPACE[5] = {0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t G_COLON[5] = {0x00, 0x36, 0x36, 0x00, 0x00};
    static const uint8_t G_PLUS[5]  = {0x08, 0x08, 0x3E, 0x08, 0x08};
    static const uint8_t G_MINUS[5] = {0x08, 0x08, 0x08, 0x08, 0x08};
    static const uint8_t G_DOT[5]   = {0x00, 0x60, 0x60, 0x00, 0x00};
    static const uint8_t G_DIGITS[10][5] = {
        {0x3E, 0x51, 0x49, 0x45, 0x3E}, /* 0 */
        {0x00, 0x42, 0x7F, 0x40, 0x00}, /* 1 */
        {0x42, 0x61, 0x51, 0x49, 0x46}, /* 2 */
        {0x21, 0x41, 0x45, 0x4B, 0x31}, /* 3 */
        {0x18, 0x14, 0x12, 0x7F, 0x10}, /* 4 */
        {0x27, 0x45, 0x45, 0x45, 0x39}, /* 5 */
        {0x3C, 0x4A, 0x49, 0x49, 0x30}, /* 6 */
        {0x01, 0x71, 0x09, 0x05, 0x03}, /* 7 */
        {0x36, 0x49, 0x49, 0x49, 0x36}, /* 8 */
        {0x06, 0x49, 0x49, 0x29, 0x1E}, /* 9 */
    };
    static const uint8_t G_ALPHA[26][5] = {
        {0x7E, 0x11, 0x11, 0x11, 0x7E}, /* A */
        {0x7F, 0x49, 0x49, 0x49, 0x36}, /* B */
        {0x3E, 0x41, 0x41, 0x41, 0x22}, /* C */
        {0x7F, 0x41, 0x41, 0x22, 0x1C}, /* D */
        {0x7F, 0x49, 0x49, 0x49, 0x41}, /* E */
        {0x7F, 0x09, 0x09, 0x09, 0x01}, /* F */
        {0x3E, 0x41, 0x49, 0x49, 0x7A}, /* G */
        {0x7F, 0x08, 0x08, 0x08, 0x7F}, /* H */
        {0x00, 0x41, 0x7F, 0x41, 0x00}, /* I */
        {0x20, 0x40, 0x41, 0x3F, 0x01}, /* J */
        {0x7F, 0x08, 0x14, 0x22, 0x41}, /* K */
        {0x7F, 0x40, 0x40, 0x40, 0x40}, /* L */
        {0x7F, 0x02, 0x0C, 0x02, 0x7F}, /* M */
        {0x7F, 0x04, 0x08, 0x10, 0x7F}, /* N */
        {0x3E, 0x41, 0x41, 0x41, 0x3E}, /* O */
        {0x7F, 0x09, 0x09, 0x09, 0x06}, /* P */
        {0x3E, 0x41, 0x51, 0x21, 0x5E}, /* Q */
        {0x7F, 0x09, 0x19, 0x29, 0x46}, /* R */
        {0x46, 0x49, 0x49, 0x49, 0x31}, /* S */
        {0x01, 0x01, 0x7F, 0x01, 0x01}, /* T */
        {0x3F, 0x40, 0x40, 0x40, 0x3F}, /* U */
        {0x1F, 0x20, 0x40, 0x20, 0x1F}, /* V */
        {0x3F, 0x40, 0x38, 0x40, 0x3F}, /* W */
        {0x63, 0x14, 0x08, 0x14, 0x63}, /* X */
        {0x07, 0x08, 0x70, 0x08, 0x07}, /* Y */
        {0x61, 0x51, 0x49, 0x45, 0x43}, /* Z */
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
        case '+': return G_PLUS;
        case '-': return G_MINUS;
        case '.': return G_DOT;
        default:  return G_SPACE;
    }
}

static void fb_draw_line(uint8_t page, const char *str)
{
    if (page >= OLED_PAGES) {
        return;
    }
    memset(s_fb[page], 0, OLED_COLS);
    size_t col = 0U;
    for (size_t i = 0U; str[i] != '\0' && (col + 6U) <= OLED_COLS; i++) {
        memcpy(&s_fb[page][col], glyph_5x7(str[i]), 5U);
        col += 6U;
    }
}

static esp_err_t oled_write_cmds(const uint8_t *cmds, size_t len)
{
    uint8_t buf[32];
    if (len + 1U > sizeof(buf)) {
        return ESP_ERR_INVALID_ARG;
    }
    buf[0] = 0x00U; /* Co=0, D/C#=0 (command stream) */
    memcpy(&buf[1], cmds, len);
    return i2c_master_transmit(s_oled_dev, buf, len + 1U, 50);
}

static esp_err_t oled_flush(void)
{
    for (uint8_t page = 0U; page < OLED_PAGES; page++) {
        const uint8_t set_pos[3] = {
            (uint8_t)(0xB0U | page),
            0x00U,
            0x10U
        };
        esp_err_t err = oled_write_cmds(set_pos, sizeof(set_pos));
        if (err != ESP_OK) {
            return err;
        }
        s_oled_pkt[0] = 0x40U; /* D/C#=1 (GDDRAM data stream) */
        memcpy(&s_oled_pkt[1], s_fb[page], OLED_COLS);
        err = i2c_master_transmit(s_oled_dev, s_oled_pkt, sizeof(s_oled_pkt), 50);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t oled_init_128x32(void)
{
    vTaskDelay(pdMS_TO_TICKS(50));

    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = BB_OLED_I2C_PORT,
        .sda_io_num = BB_OLED_PIN_SDA,
        .scl_io_num = BB_OLED_PIN_SCL,
        .glitch_ignore_cnt = 7,
        .flags = { .enable_internal_pullup = true },
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_oled_bus);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t found_addr = 0U;
    for (uint8_t addr = 0x08U; addr <= 0x77U; addr++) {
        if (i2c_master_probe(s_oled_bus, addr, 20) == ESP_OK) {
            ESP_LOGI(TAG, "I2C1 device found at 0x%02X", addr);
            if (addr == 0x3CU || addr == 0x3DU || found_addr == 0U) {
                found_addr = addr;
            }
        }
    }
    if (found_addr == 0U) {
        ESP_LOGE(TAG, "No I2C1 device responded on GPIO%d(SDA)/GPIO%d(SCL)",
                 (int)BB_OLED_PIN_SDA, (int)BB_OLED_PIN_SCL);
        return ESP_ERR_NOT_FOUND;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = found_addr,
        .scl_speed_hz = 100000,
    };
    err = i2c_master_bus_add_device(s_oled_bus, &dev_cfg, &s_oled_dev);
    if (err != ESP_OK) {
        return err;
    }

    static const uint8_t init_seq[] = {
        0xAE,       /* Display OFF */
        0xD5, 0x80, /* Clock divide / osc */
        0xA8, 0x1F, /* Multiplex ratio = 31 (128x32) */
        0xD3, 0x00, /* Display offset = 0 */
        0x40,       /* Start line = 0 */
        0x8D, 0x14, /* Charge pump ON */
        0x20, 0x02, /* Page addressing mode */
        0xA1,       /* Segment remap */
        0xC8,       /* COM scan direction remapped */
        0xDA, 0x02, /* COM pins = 0x02 (128x32) */
        0x81, 0x8F, /* Contrast */
        0xD9, 0xF1, /* Pre-charge */
        0xDB, 0x40, /* VCOMH deselect */
        0xA4,       /* Output follows RAM */
        0xA6,       /* Normal display */
        0x2E,       /* Disable scroll */
        0xAF        /* Display ON */
    };
    err = oled_write_cmds(init_seq, sizeof(init_seq));
    if (err != ESP_OK) {
        return err;
    }

    memset(s_fb, 0, sizeof(s_fb));
    fb_draw_line(0U, "NON-CONFLICT HW");
    fb_draw_line(1U, "INITIALIZING...");
    return oled_flush();
}

/**
 * Diagnostic scan on I2C0 (only run if bb_mpu6050_init fails on 0x68)
 * to distinguish AD0=HIGH (0x69) vs wiring/power fault.
 */
static uint8_t scan_i2c0_for_mpu(void)
{
    i2c_master_bus_handle_t bus = NULL;
    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = BB_MPU_I2C_PORT,
        .sda_io_num = BB_MPU_PIN_SDA,
        .scl_io_num = BB_MPU_PIN_SCL,
        .glitch_ignore_cnt = 7,
        .flags = { .enable_internal_pullup = true },
    };
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK) {
        return 0U;
    }

    uint8_t found = 0U;
    for (uint8_t addr = 0x08U; addr <= 0x77U; addr++) {
        if (i2c_master_probe(bus, addr, 20) == ESP_OK) {
            ESP_LOGW(TAG, "I2C0 diagnostic scan found device at 0x%02X", addr);
            if (addr == 0x68U || addr == 0x69U || found == 0U) {
                found = addr;
            }
        }
    }
    if (found == 0U) {
        ESP_LOGE(TAG, "I2C0 scan found NO devices on GPIO%d(SDA)/GPIO%d(SCL)",
                 (int)BB_MPU_PIN_SDA, (int)BB_MPU_PIN_SCL);
    }

    (void)i2c_del_master_bus(bus);
    return found;
}

static bool init_sdcard_nonconflict(int64_t *out_self_test_ms)
{
    (void)gpio_set_pull_mode(BB_SD_PIN_MOSI, GPIO_PULLUP_ONLY);
    (void)gpio_set_pull_mode(BB_SD_PIN_MISO, GPIO_PULLUP_ONLY);
    (void)gpio_set_pull_mode(BB_SD_PIN_SCLK, GPIO_PULLUP_ONLY);
    (void)gpio_set_pull_mode(BB_SD_PIN_CS,   GPIO_PULLUP_ONLY);

    bb_storage_config_t sd_cfg = BB_STORAGE_CONFIG_DEFAULT();
    sd_cfg.host_id        = BB_SD_SPI_HOST;
    sd_cfg.gpio_mosi      = BB_SD_PIN_MOSI;
    sd_cfg.gpio_miso      = BB_SD_PIN_MISO;
    sd_cfg.gpio_sclk      = BB_SD_PIN_SCLK;
    sd_cfg.gpio_cs        = BB_SD_PIN_CS;
    sd_cfg.max_open_files = BB_SD_MAX_OPEN_FILES;
    sd_cfg.max_freq_khz   = BB_SD_MAX_FREQ_KHZ;

    esp_err_t err = bb_storage_init(&sd_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD mount at %d kHz failed (%s); retrying at 1000 kHz...",
                 BB_SD_MAX_FREQ_KHZ, esp_err_to_name(err));
        sd_cfg.max_freq_khz = 1000;
        err = bb_storage_init(&sd_cfg);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD bb_storage_init failed: %s", esp_err_to_name(err));
        return false;
    }

    int64_t t0 = esp_timer_get_time();
    err = bb_storage_self_test();
    int64_t dt_ms = (esp_timer_get_time() - t0) / 1000LL;
    if (out_self_test_ms != NULL) {
        *out_self_test_ms = dt_ms;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD bb_storage_self_test failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

void app_main(void)
{
    /* Wait 5 seconds so native USB-Serial/JTAG (/dev/ttyACM0) re-enumerates before logging */
    vTaskDelay(pdMS_TO_TICKS(5000));

    ESP_LOGI(TAG, "=== Concurrent Non-Conflict Test: SD(SPI2) + BMI160(SPI3) + MPU6050(I2C0) + OLED(I2C1) ===");

    /* 1. OLED 128x32 on I2C_NUM_1 */
    bool oled_ok = (oled_init_128x32() == ESP_OK);
    ESP_LOGI(TAG, "[1/4] OLED 128x32 (I2C1 SDA=%d SCL=%d): %s",
             (int)BB_OLED_PIN_SDA, (int)BB_OLED_PIN_SCL, oled_ok ? "OK" : "FAIL");

    /* 2. MicroSD on SPI2_HOST */
    int64_t sd_last_ms = 0;
    bool sd_ok = init_sdcard_nonconflict(&sd_last_ms);
    ESP_LOGI(TAG, "[2/4] microSD (SPI2 CS=%d MOSI=%d SCLK=%d MISO=%d): %s (self_test=%lld ms)",
             (int)BB_SD_PIN_CS, (int)BB_SD_PIN_MOSI, (int)BB_SD_PIN_SCLK, (int)BB_SD_PIN_MISO,
             sd_ok ? "OK" : "FAIL", (long long)sd_last_ms);

    /* 3. MPU6050 on I2C_NUM_0 */
    bb_mpu6050_config_t mpu_cfg = BB_MPU6050_CONFIG_DEFAULT();
    mpu_cfg.i2c_port     = BB_MPU_I2C_PORT;
    mpu_cfg.sda_io_num   = BB_MPU_PIN_SDA;
    mpu_cfg.scl_io_num   = BB_MPU_PIN_SCL;
    mpu_cfg.dev_addr     = BB_MPU_I2C_ADDR;
    mpu_cfg.scl_speed_hz = BB_MPU_SCL_HZ;
    bool mpu_ok = (bb_mpu6050_init(&mpu_cfg) == ESP_OK && bb_mpu6050_self_test() == ESP_OK);
    if (!mpu_ok) {
        uint8_t alt_addr = scan_i2c0_for_mpu();
        if (alt_addr == 0x69U) {
            ESP_LOGW(TAG, "Retrying MPU6050 at AD0=HIGH address 0x69...");
            mpu_cfg.dev_addr = 0x69U;
            mpu_ok = (bb_mpu6050_init(&mpu_cfg) == ESP_OK && bb_mpu6050_self_test() == ESP_OK);
        }
    }
    ESP_LOGI(TAG, "[3/4] MPU6050 (I2C0 SDA=%d SCL=%d addr=0x%02X): %s",
             (int)BB_MPU_PIN_SDA, (int)BB_MPU_PIN_SCL, mpu_cfg.dev_addr, mpu_ok ? "OK" : "FAIL");

    /* 4. BMI160 on SPI3_HOST */
    bb_bmi160_config_t bmi_cfg = BB_BMI160_CONFIG_DEFAULT();
    bmi_cfg.host_id        = BB_BMI160_SPI_HOST;
    bmi_cfg.mosi_io_num    = BB_BMI160_PIN_MOSI;
    bmi_cfg.miso_io_num    = BB_BMI160_PIN_MISO;
    bmi_cfg.sclk_io_num    = BB_BMI160_PIN_SCLK;
    bmi_cfg.cs_io_num      = BB_BMI160_PIN_CS;
    bmi_cfg.clock_speed_hz = BB_BMI160_CLK_HZ;
    bool bmi_ok = (bb_bmi160_init(&bmi_cfg) == ESP_OK && bb_bmi160_self_test() == ESP_OK);
    ESP_LOGI(TAG, "[4/4] BMI160 (SPI3 CS=%d MOSI=%d SCLK=%d MISO=%d): %s",
             (int)BB_BMI160_PIN_CS, (int)BB_BMI160_PIN_MOSI,
             (int)BB_BMI160_PIN_SCLK, (int)BB_BMI160_PIN_MISO,
             bmi_ok ? "OK" : "FAIL");

    ESP_LOGI(TAG, "=== INIT SUMMARY: SD=%s | MPU6050=%s | BMI160=%s | OLED=%s ===",
             sd_ok ? "OK" : "FAIL", mpu_ok ? "OK" : "FAIL",
             bmi_ok ? "OK" : "FAIL", oled_ok ? "OK" : "FAIL");

    uint32_t tick = 0U;
    uint32_t mpu_err_cnt = 0U;
    uint32_t bmi_err_cnt = 0U;
    uint32_t sd_runs = sd_ok ? 1U : 0U;
    uint32_t sd_err_cnt = sd_ok ? 0U : 1U;
    uint32_t oled_err_cnt = oled_ok ? 0U : 1U;

    while (true) {
        bb_mpu6050_sample_t mpu = {0};
        bb_bmi160_sample_t bmi = {0};
        bool got_mpu = mpu_ok && (bb_mpu6050_read_sample(&mpu) == ESP_OK);
        bool got_bmi = bmi_ok && (bb_bmi160_read_sample(&bmi) == ESP_OK);

        if (mpu_ok && !got_mpu) {
            mpu_err_cnt++;
        }
        if (bmi_ok && !got_bmi) {
            bmi_err_cnt++;
        }

        /* Every 5 seconds (50 * 100 ms), run a live SD write/read/CRC32 self-test concurrently */
        if (sd_ok && tick > 0U && (tick % 50U) == 0U) {
            int64_t t0 = esp_timer_get_time();
            esp_err_t sd_err = bb_storage_self_test();
            sd_last_ms = (esp_timer_get_time() - t0) / 1000LL;
            sd_runs++;
            if (sd_err != ESP_OK) {
                sd_err_cnt++;
                ESP_LOGE(TAG, "Concurrent SD self-test FAILED: %s", esp_err_to_name(sd_err));
            }
        }

        if ((tick % 5U) == 0U) {
            if (oled_ok) {
                char line[24];
                snprintf(line, sizeof(line), "SD:%s M:%s B:%s",
                         (sd_ok && sd_err_cnt == 0U) ? "OK" : "ER",
                         got_mpu ? "OK" : "ER",
                         got_bmi ? "OK" : "ER");
                fb_draw_line(0U, line);
                snprintf(line, sizeof(line), "MPU Z:%+ld MG", (long)mpu.accel_z_mg);
                fb_draw_line(1U, line);
                snprintf(line, sizeof(line), "BMI Z:%+ld MG", (long)bmi.accel_z_mg);
                fb_draw_line(2U, line);
                snprintf(line, sizeof(line), "SDRUN:%lu ERR:%lu",
                         (unsigned long)sd_runs,
                         (unsigned long)(mpu_err_cnt + bmi_err_cnt + sd_err_cnt + oled_err_cnt));
                fb_draw_line(3U, line);
                if (oled_flush() != ESP_OK) {
                    oled_err_cnt++;
                }
            }

            ESP_LOGI(TAG,
                     "MPU[%s e=%lu]:(%ld,%ld,%ld)mg | BMI[%s e=%lu]:(%ld,%ld,%ld)mg | "
                     "SD[runs=%lu e=%lu %lldms] | OLED[e=%lu]",
                     got_mpu ? "OK" : "ERR", (unsigned long)mpu_err_cnt,
                     (long)mpu.accel_x_mg, (long)mpu.accel_y_mg, (long)mpu.accel_z_mg,
                     got_bmi ? "OK" : "ERR", (unsigned long)bmi_err_cnt,
                     (long)bmi.accel_x_mg, (long)bmi.accel_y_mg, (long)bmi.accel_z_mg,
                     (unsigned long)sd_runs, (unsigned long)sd_err_cnt, (long long)sd_last_ms,
                     (unsigned long)oled_err_cnt);
        }

        tick++;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
