#ifndef HCSR04_CONFIG_H
#define HCSR04_CONFIG_H

#include "driver/gpio.h"

// Primary pin selection
#define HCSR04_TRIG_GPIO GPIO_NUM_7
#define HCSR04_ECHO_GPIO GPIO_NUM_6

// Fallback pin selection (use these if GPIO32/33 are unavailable)
#define HCSR04_TRIG_GPIO_ALT GPIO_NUM_7
#define HCSR04_ECHO_GPIO_ALT GPIO_NUM_6

#endif
