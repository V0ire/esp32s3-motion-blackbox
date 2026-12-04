#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_log.h"

#include "board_config.h"
#include "blackbox_storage.h"

static const char *TAG = "sd_test";

DMA_ATTR static uint8_t s_tx[16];
DMA_ATTR static uint8_t s_rx[16];

static void probe_miso_line(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BB_SD_PIN_MISO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    (void)gpio_config(&io);
    vTaskDelay(pdMS_TO_TICKS(5));
    int lvl_pu = gpio_get_level(BB_SD_PIN_MISO);

    io.pull_up_en = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_ENABLE;
    (void)gpio_config(&io);
    vTaskDelay(pdMS_TO_TICKS(5));
    int lvl_pd = gpio_get_level(BB_SD_PIN_MISO);

    (void)gpio_reset_pin(BB_SD_PIN_MISO);
    ESP_LOGI(TAG, "MISO (GPIO%d) electrical check: with_pullup=%d, with_pulldown=%d",
             (int)BB_SD_PIN_MISO, lvl_pu, lvl_pd);
    if (lvl_pu == 0 && lvl_pd == 0) {
        ESP_LOGW(TAG, "MISO is held LOW even with pull-up (possible short to GND or unpowered module)");
    }
}

static void probe_raw_cmd0(void)
{
    /* Manual 400 kHz CMD0 probe to distinguish 0xFF (no reply) vs 0x00 (short) vs 0x01 (OK). */
    gpio_config_t cs_io = {
        .pin_bit_mask = (1ULL << BB_SD_PIN_CS),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    (void)gpio_config(&cs_io);
    (void)gpio_set_level(BB_SD_PIN_CS, 1);

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = BB_SD_PIN_MOSI,
        .miso_io_num = BB_SD_PIN_MISO,
        .sclk_io_num = BB_SD_PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 64
    };
    if (spi_bus_initialize(BB_SD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO) != ESP_OK) {
        ESP_LOGE(TAG, "Raw probe spi_bus_initialize failed");
        return;
    }

    spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = 400000,
        .mode = 0,
        .spics_io_num = -1, /* Control CS manually for >=74 dummy clocks */
        .queue_size = 1
    };
    spi_device_handle_t dev = NULL;
    if (spi_bus_add_device(BB_SD_SPI_HOST, &dev_cfg, &dev) != ESP_OK) {
        (void)spi_bus_free(BB_SD_SPI_HOST);
        return;
    }

    /* 1. Send 80 clocks (10 bytes of 0xFF) with CS HIGH */
    memset(s_tx, 0xFF, 10U);
    spi_transaction_t t = {
        .length = 10U * 8U,
        .tx_buffer = s_tx,
        .rx_buffer = s_rx
    };
    (void)spi_device_polling_transmit(dev, &t);

    /* 2. Pull CS LOW and send CMD0 (0x40 00 00 00 00 95) + 10 dummy bytes */
    (void)gpio_set_level(BB_SD_PIN_CS, 0);
    s_tx[0] = 0x40U;
    s_tx[1] = 0x00U;
    s_tx[2] = 0x00U;
    s_tx[3] = 0x00U;
    s_tx[4] = 0x00U;
    s_tx[5] = 0x95U;
    memset(&s_tx[6], 0xFF, 10U);
    memset(s_rx, 0xAA, 16U);

    t.length = 16U * 8U;
    esp_err_t err = spi_device_polling_transmit(dev, &t);
    (void)gpio_set_level(BB_SD_PIN_CS, 1);

    if (err == ESP_OK) {
        ESP_LOGI(TAG,
                 "Raw CMD0 RX[6..15]: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X "
                 "(expect 0x01)",
                 s_rx[6], s_rx[7], s_rx[8], s_rx[9], s_rx[10],
                 s_rx[11], s_rx[12], s_rx[13], s_rx[14], s_rx[15]);
    } else {
        ESP_LOGE(TAG, "Raw CMD0 transmit failed: %s", esp_err_to_name(err));
    }

    (void)spi_bus_remove_device(dev);
    (void)spi_bus_free(BB_SD_SPI_HOST);
    (void)gpio_reset_pin(BB_SD_PIN_CS);
}

void app_main(void)
{
    /* Wait 5 seconds so native USB-Serial/JTAG (/dev/ttyACM0) re-enumerates before logging */
    vTaskDelay(pdMS_TO_TICKS(5000));

    ESP_LOGI(TAG, "=== v474 SD Card Diagnostic Test (SPI2_HOST) ===");
    ESP_LOGI(TAG, "Pins: CS=%d, MOSI=%d, SCLK=%d, MISO=%d",
             (int)BB_SD_PIN_CS, (int)BB_SD_PIN_MOSI,
             (int)BB_SD_PIN_SCLK, (int)BB_SD_PIN_MISO);

    vTaskDelay(pdMS_TO_TICKS(100));
    probe_miso_line();
    probe_raw_cmd0();

    /* Enable pull-ups before SDSPI mount */
    (void)gpio_set_pull_mode(BB_SD_PIN_MOSI, GPIO_PULLUP_ONLY);
    (void)gpio_set_pull_mode(BB_SD_PIN_MISO, GPIO_PULLUP_ONLY);
    (void)gpio_set_pull_mode(BB_SD_PIN_SCLK, GPIO_PULLUP_ONLY);
    (void)gpio_set_pull_mode(BB_SD_PIN_CS,   GPIO_PULLUP_ONLY);

    bb_storage_config_t cfg = BB_STORAGE_CONFIG_DEFAULT();
    cfg.host_id        = BB_SD_SPI_HOST;
    cfg.gpio_mosi      = BB_SD_PIN_MOSI;
    cfg.gpio_miso      = BB_SD_PIN_MISO;
    cfg.gpio_sclk      = BB_SD_PIN_SCLK;
    cfg.gpio_cs        = BB_SD_PIN_CS;
    cfg.max_open_files = BB_SD_MAX_OPEN_FILES;
    cfg.max_freq_khz   = 1000; /* 1 MHz breadboard-friendly test speed */

    ESP_LOGI(TAG, "Mounting FAT32 SD card via bb_storage_init (1 MHz)...");
    esp_err_t err = bb_storage_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bb_storage_init FAILED: %s (0x%x), status=%s",
                 esp_err_to_name(err), (unsigned)err,
                 bb_storage_status_to_str(bb_storage_get_status()));
        return;
    }

    err = bb_storage_self_test();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bb_storage_self_test FAILED: %s", esp_err_to_name(err));
        return;
    }

    char files[16][BB_STORAGE_MAX_FILENAME_LEN];
    size_t count = 0U;
    err = bb_storage_list_completed_events(files, 16U, &count);
    ESP_LOGI(TAG, "SD MOUNT + SELF-TEST PASS! Completed event files found: %u (list=%s)",
             (unsigned)count, esp_err_to_name(err));
    for (size_t i = 0U; i < count; i++) {
        ESP_LOGI(TAG, "  [%u] %s", (unsigned)i, files[i]);
    }
}
