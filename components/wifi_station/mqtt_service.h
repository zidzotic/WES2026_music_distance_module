#ifndef MQTT_SERVICE_H
#define MQTT_SERVICE_H

#include <stdint.h>

void mqtt_init(void);
void mqtt_send_message(char* topic ,uint8_t* message, int len);

#endif