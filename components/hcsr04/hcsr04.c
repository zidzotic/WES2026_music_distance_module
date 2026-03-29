#include "hcsr04.h"

#include <stdbool.h>

#include "driver/gpio.h"
#include "rom/ets_sys.h"
#include "esp_timer.h"

#define HCSR04_TRIG_SETTLE_US        2
#define HCSR04_TRIG_PULSE_US         10
#define HCSR04_WAIT_ECHO_HIGH_US     30000
#define HCSR04_WAIT_ECHO_LOW_US      30000

static gpio_num_t s_trig_pin = GPIO_NUM_NC;
static gpio_num_t s_echo_pin = GPIO_NUM_NC;
static bool s_initialized = false;

esp_err_t hcsr04_init(gpio_num_t trig, gpio_num_t echo)
{
    if (trig == GPIO_NUM_NC || echo == GPIO_NUM_NC) {
        return ESP_ERR_INVALID_ARG;
    }

    if (trig >= GPIO_NUM_MAX || echo >= GPIO_NUM_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!GPIO_IS_VALID_OUTPUT_GPIO(trig) || !GPIO_IS_VALID_GPIO(echo)) {
        return ESP_ERR_INVALID_ARG;
    }

    gpio_config_t trig_cfg = {
        .pin_bit_mask = (1ULL << trig),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    esp_err_t err = gpio_config(&trig_cfg);
    if (err != ESP_OK) {
        return err;
    }

    gpio_config_t echo_cfg = {
        .pin_bit_mask = (1ULL << echo),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    err = gpio_config(&echo_cfg);
    if (err != ESP_OK) {
        return err;
    }

    // Keep TRIG low when initialized.
    err = gpio_set_level(trig, 0);
    if (err != ESP_OK) {
        return err;
    }

    s_trig_pin = trig;
    s_echo_pin = echo;
    s_initialized = true;

    return ESP_OK;
}

esp_err_t hcsr04_read_cm(uint32_t *distance_cm)
{
    if (distance_cm == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_initialized || s_trig_pin == GPIO_NUM_NC || s_echo_pin == GPIO_NUM_NC) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = gpio_set_level(s_trig_pin, 0);
    if (err != ESP_OK) {
        return err;
    }

    ets_delay_us(HCSR04_TRIG_SETTLE_US);

    err = gpio_set_level(s_trig_pin, 1);
    if (err != ESP_OK) {
        return err;
    }

    ets_delay_us(HCSR04_TRIG_PULSE_US);

    err = gpio_set_level(s_trig_pin, 0);
    if (err != ESP_OK) {
        return err;
    }

    int64_t wait_start_us = esp_timer_get_time();
    while (gpio_get_level(s_echo_pin) == 0) {
        if ((esp_timer_get_time() - wait_start_us) > HCSR04_WAIT_ECHO_HIGH_US) {
            return ESP_ERR_TIMEOUT;
        }
    }

    int64_t echo_start_us = esp_timer_get_time();
    while (gpio_get_level(s_echo_pin) == 1) {
        if ((esp_timer_get_time() - echo_start_us) > HCSR04_WAIT_ECHO_LOW_US) {
            return ESP_ERR_TIMEOUT;
        }
    }

    int64_t pulse_us = esp_timer_get_time() - echo_start_us;
    if (pulse_us <= 0) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    // HC-SR04 approximation: distance_cm ~= pulse_us / 58.
    *distance_cm = (uint32_t)((pulse_us + 29) / 58);

    return ESP_OK;
}
