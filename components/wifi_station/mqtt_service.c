#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "esp_wifi.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "mqtt_client.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"

#include "lwip/sockets.h"
#include "lwip/dns.h"
#include "lwip/netdb.h"
#include <stdatomic.h>

#include "esp_log.h"

#include "wifi_station.h"



static const char *TAG = "mqtt_service";

#define SERVER_MQTT_TLS "mqtts://192.168.1.136:8883"
#define SERVER_MQTT "mqtt://192.168.1.136:1883"

/*
extern const uint8_t ca_crt_start[] asm("_binary_ca_crt_start");
extern const uint8_t ca_crt_end[]   asm("_binary_ca_crt_end");

extern const uint8_t esp01_crt_start[] asm("_binary_esp01_crt_start");
extern const uint8_t esp01_crt_end[]   asm("_binary_esp01_crt_end");

extern const uint8_t esp01_key_start[] asm("_binary_esp01_key_start");
extern const uint8_t esp01_key_end[]   asm("_binary_esp01_key_end");
*/

esp_mqtt_client_handle_t client = NULL;

volatile bool x = false;

/*
 * @brief Event handler registered to receive MQTT events
 *
 *  This function is called by the MQTT client event loop.
 *
 * @param handler_args user data registered to the event.
 * @param base Event base for the handler(always MQTT Base in this example).
 * @param event_id The id for the received event.
 * @param event_data The data for the event, esp_mqtt_event_handle_t.
 */
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    ESP_LOGD(TAG, "Event dispatched from event loop base=%s, event_id=%" PRIi32 "", base, event_id);
    esp_mqtt_event_handle_t event = event_data;
    esp_mqtt_client_handle_t client = event->client;
    int msg_id;
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTT_EVENT_CONNECTED");
        x=true;
        //msg_id = esp_mqtt_client_publish(client, "/topic/qos1", "data_3", 0, 1, 0);
        //ESP_LOGI(TAG, "sent publish successful, msg_id=%d", msg_id);

        msg_id = esp_mqtt_client_subscribe(client, "scada/#", 0);
        ESP_LOGI(TAG, "sent subscribe successful, msg_id=%d", msg_id);
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "MQTT_EVENT_DISCONNECTED");
        break;

    case MQTT_EVENT_SUBSCRIBED:
        ESP_LOGI(TAG, "MQTT_EVENT_SUBSCRIBED, msg_id=%d", event->msg_id);
        break;
    case MQTT_EVENT_UNSUBSCRIBED:
        ESP_LOGI(TAG, "MQTT_EVENT_UNSUBSCRIBED, msg_id=%d", event->msg_id);
        break;
    case MQTT_EVENT_PUBLISHED:
        ESP_LOGI(TAG, "MQTT_EVENT_PUBLISHED, msg_id=%d", event->msg_id);
        break;
    case MQTT_EVENT_DATA:
        ESP_LOGI(TAG, "MQTT_EVENT_DATA");
        printf("TOPIC=%.*s\r\n", event->topic_len, event->topic);
        printf("DATA=%.*s\r\n", event->data_len, event->data);
        break;
    case MQTT_EVENT_ERROR:
        ESP_LOGI(TAG, "MQTT_EVENT_ERROR");
        break;
    default:
        ESP_LOGI(TAG, "Other event id:%d", event->event_id);
        break;
    }
}

/*
static void mqtt_app_init_tls(void)
{
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = SERVER_MQTT_TLS,
        .broker.verification.certificate = (const char *)ca_crt_start,
        .credentials = {
            .authentication = {
                .certificate = (const char *)esp01_crt_start,
                .key = (const char *)esp01_key_start,
            },
        },
        .network.disable_auto_reconnect = false,
        .network.reconnect_timeout_ms = 2000,
        .buffer.size = 4096,
        .outbox.limit = 14 * 1024, 
    };

    client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);   
}
*/

static void mqtt_app_init(void)
{
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = SERVER_MQTT,
        .network.disable_auto_reconnect = false,
        .network.reconnect_timeout_ms = 2000,
        .buffer.size = 4096,
        .outbox.limit = 14 * 1024,
    };

    client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
}

static void mqtt_app_start(void)
{
    ESP_LOGI(TAG, "Stariting mqtt client...");
    esp_mqtt_client_start(client);
}

static void mqtt_app_stop(void)
{
    if (client == NULL)
    {
        return;
    }
    esp_mqtt_client_stop(client);
    esp_mqtt_client_destroy(client);

    client = NULL;
}


static void mqtt_task(void *arg)
{
    EventGroupHandle_t net_events = network_get_event_group();

    while (1)
    {
        xEventGroupWaitBits(
            net_events,
            NETWORK_CONNECTED_BIT,
            pdFALSE,
            pdTRUE,
            portMAX_DELAY);

        mqtt_app_start();

        while (xEventGroupGetBits(net_events) & NETWORK_CONNECTED_BIT)
        {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }

        mqtt_app_stop();
    }
}

void mqtt_init(void)
{
    mqtt_app_init();
    xTaskCreate(mqtt_task, "mqtt_task", 4096, NULL, 5, NULL);
}

void mqtt_send_message(char* topic ,uint8_t* message, int len)
{    
    esp_mqtt_client_publish(client, (const char*)topic, (const char*)message, len, 0,0);
}