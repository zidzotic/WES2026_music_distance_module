#ifndef SD_CARD_H
#define SD_CARD_H

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SD_CARD_MOUNT_POINT "/sdcard"
#define SD_CARD_MAX_CHAR_SIZE 128

esp_err_t sd_card_spi_bus_init(void);
esp_err_t sd_card_init_on_existing_spi();

esp_err_t sd_card_mount(void);
esp_err_t sd_card_deinit(void);
bool sd_card_is_mounted(void);
const char *sd_card_get_mount_point(void);
esp_err_t sd_card_write_text_file(const char *path, const char *text);
esp_err_t sd_card_read_text_file(const char *path, char *out_buf, size_t out_buf_size);
esp_err_t sd_card_test(void);

#ifdef __cplusplus
}
#endif

#endif