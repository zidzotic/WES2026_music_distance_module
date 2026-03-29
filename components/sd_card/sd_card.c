#include "sd_card.h"
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"

#define SD_SPI_HOST SPI2_HOST
#define SD_PIN_MISO GPIO_NUM_21
#define SD_PIN_MOSI GPIO_NUM_19
#define SD_PIN_SCLK GPIO_NUM_18
#define SD_PIN_CS GPIO_NUM_5

static const char *TAG = "sd_card";
static sdmmc_card_t *s_card = NULL;
static bool s_mounted = false;
static bool s_spi_inited = true;

esp_err_t sd_card_spi_bus_init(void)
{
    if (s_spi_inited) {
        ESP_LOGW(TAG, "SPI bus already initialized");
        return ESP_OK;
    }

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = SD_PIN_MOSI,
        .miso_io_num = SD_PIN_MISO,
        .sclk_io_num = SD_PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };

    esp_err_t ret = spi_bus_initialize(SD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_ERROR_CHECK(gpio_set_direction(SD_PIN_CS, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(SD_PIN_CS, 1));

    s_spi_inited = true;
    ESP_LOGI(TAG, "SPI bus initialized, host=%d", (int)SD_SPI_HOST);
    return ESP_OK;
}


esp_err_t sd_card_init_on_existing_spi()
{
    if (s_mounted) {
        ESP_LOGW(TAG, "SD card already mounted");
        return ESP_OK;
    }
    s_spi_inited = true;

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = 400;

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.host_id = SPI2_HOST;
    slot_config.gpio_cs = SD_PIN_CS;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024
    };

    ESP_LOGI(TAG, "Mounting SD card on existing SPI host %d, CS=%d", SPI2_HOST, (int)SD_PIN_CS);

    esp_err_t ret = esp_vfs_fat_sdspi_mount(SD_CARD_MOUNT_POINT, &host, &slot_config, &mount_config, &s_card);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_vfs_fat_sdspi_mount failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_mounted = true;
    sdmmc_card_print_info(stdout, s_card);
    ESP_LOGI(TAG, "SD card mounted at %s", SD_CARD_MOUNT_POINT);
    
    return ESP_OK;
}

esp_err_t sd_card_mount(void)
{
    if (!s_spi_inited) {
        ESP_LOGE(TAG, "SPI bus not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    if (s_mounted) {
        ESP_LOGW(TAG, "SD card already mounted");
        return ESP_OK;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SD_SPI_HOST;
    host.max_freq_khz = 400;

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.host_id = SD_SPI_HOST;
    slot_config.gpio_cs = SD_PIN_CS;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024
    };

    ESP_LOGI(TAG, "Mounting SD card, host=%d, CS=%d, freq=%d kHz", (int)SD_SPI_HOST, (int)SD_PIN_CS, (int)host.max_freq_khz);

    esp_err_t ret = esp_vfs_fat_sdspi_mount(SD_CARD_MOUNT_POINT, &host, &slot_config, &mount_config, &s_card);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_vfs_fat_sdspi_mount failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_mounted = true;
    sdmmc_card_print_info(stdout, s_card);
    ESP_LOGI(TAG, "SD card mounted at %s", SD_CARD_MOUNT_POINT);
    return ESP_OK;
}

esp_err_t sd_card_deinit(void)
{
    if (!s_mounted || s_card == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_vfs_fat_sdcard_unmount(SD_CARD_MOUNT_POINT, s_card);
    s_card = NULL;
    s_mounted = false;

    ESP_LOGI(TAG, "SD card unmounted");
    return ESP_OK;
}

bool sd_card_is_mounted(void)
{
    return s_mounted;
}

const char *sd_card_get_mount_point(void)
{
    return SD_CARD_MOUNT_POINT;
}

esp_err_t sd_card_write_text_file(const char *path, const char *text)
{
    if (!s_mounted) {
        ESP_LOGE(TAG, "SD card is not mounted");
        return ESP_ERR_INVALID_STATE;
    }

    if (path == NULL || text == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    FILE *f = fopen(path, "w");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open file for writing: %s", path);
        return ESP_FAIL;
    }

    fprintf(f, "%s", text);
    fclose(f);

    ESP_LOGI(TAG, "File written: %s", path);
    return ESP_OK;
}

esp_err_t sd_card_read_text_file(const char *path, char *out_buf, size_t out_buf_size)
{
    if (!s_mounted) {
        ESP_LOGE(TAG, "SD card is not mounted");
        return ESP_ERR_INVALID_STATE;
    }

    if (path == NULL || out_buf == NULL || out_buf_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    FILE *f = fopen(path, "r");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open file for reading: %s", path);
        return ESP_FAIL;
    }

    memset(out_buf, 0, out_buf_size);

    if (fgets(out_buf, out_buf_size, f) == NULL) {
        fclose(f);
        ESP_LOGE(TAG, "Failed to read file: %s", path);
        return ESP_FAIL;
    }

    fclose(f);

    char *pos = strchr(out_buf, '\n');
    if (pos != NULL) {
        *pos = '\0';
    }

    ESP_LOGI(TAG, "File read: %s -> %s", path, out_buf);
    return ESP_OK;
}

esp_err_t sd_card_test(void)
{
    if (!s_mounted) {
        ESP_LOGE(TAG, "SD card is not mounted");
        return ESP_ERR_INVALID_STATE;
    }

    char read_buf[SD_CARD_MAX_CHAR_SIZE];
    const char *file_path = SD_CARD_MOUNT_POINT "/test.txt";

    esp_err_t ret = sd_card_write_text_file(file_path, "Hello from ESP32 SD card\n");
    if (ret != ESP_OK) {
        return ret;
    }

    ret = sd_card_read_text_file(file_path, read_buf, sizeof(read_buf));
    if (ret != ESP_OK) {
        return ret;
    }

    ESP_LOGI(TAG, "SD test OK");
    return ESP_OK;
}