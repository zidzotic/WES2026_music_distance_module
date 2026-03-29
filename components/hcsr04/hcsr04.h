#ifndef HCSR04_H
#define HCSR04_H

#include <stdint.h>

#include "driver/gpio.h"
#include "esp_err.h"
#include "hcsr04_config.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t hcsr04_init(gpio_num_t trig, gpio_num_t echo);
esp_err_t hcsr04_read_cm(uint32_t *distance_cm);

#ifdef __cplusplus
}
#endif

#endif
