#include "uart_link_slave.h"

#include <string.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_check.h"

#include "link_protocol.h"
#include "link_crc.h"
#include "driver/gpio.h"



static const char *TAG = "uart_link_slave";

/* sporedni uređaj */
#define SLAVE_UART_NUM          UART_NUM_1
#define SLAVE_UART_TX_GPIO      GPIO_NUM_47
#define SLAVE_UART_RX_GPIO      GPIO_NUM_21
#define SLAVE_UART_BAUDRATE     115200
#define SLAVE_UART_RX_BUF_SIZE  1024
#define SLAVE_UART_TX_BUF_SIZE  1024
#define SLAVE_UART_TASK_STACK   4096
#define SLAVE_UART_TASK_PRIO    8

static TaskHandle_t s_slave_rx_task = NULL;
static uart_link_slave_ops_t s_ops;

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static esp_err_t uart_link_slave_send_packet(uint8_t type, uint8_t cmd, uint8_t seq, const uint8_t *payload, uint16_t len)
{
    ESP_LOGI(TAG, "Sending response: type=0x%02X cmd=0x%02X seq=%u len=%u", type, cmd, seq, len);
    if (len > LINK_MAX_PAYLOAD) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t frame[LINK_MAX_FRAME_SIZE];
    size_t pos = 0;

    frame[pos++] = LINK_SOF1;
    frame[pos++] = LINK_SOF2;
    frame[pos++] = type;
    frame[pos++] = cmd;
    frame[pos++] = seq;
    wr_le16(&frame[pos], len);
    pos += 2;

    if (len > 0 && payload != NULL) {
        memcpy(&frame[pos], payload, len);
        pos += len;
    }

    uint16_t crc = link_crc16_ccitt(frame, pos);
    wr_le16(&frame[pos], crc);
    pos += 2;

    int written = uart_write_bytes(SLAVE_UART_NUM, (const char *)frame, pos);
    if (written != (int)pos) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

static bool uart_link_slave_parse_frame(const uint8_t *frame, size_t frame_len, link_packet_t *out_pkt)
{
    if (frame_len < LINK_FRAME_OVERHEAD) {
        return false;
    }

    if (frame[0] != LINK_SOF1 || frame[1] != LINK_SOF2) {
        return false;
    }

    uint16_t len = rd_le16(&frame[5]);
    if (len > LINK_MAX_PAYLOAD) {
        return false;
    }

    if (frame_len != (size_t)(7 + len + 2)) {
        return false;
    }

    uint16_t crc_rx = rd_le16(&frame[7 + len]);
    uint16_t crc_calc = link_crc16_ccitt(frame, 7 + len);
    if (crc_rx != crc_calc) {
        return false;
    }

    out_pkt->type = frame[2];
    out_pkt->cmd = frame[3];
    out_pkt->seq = frame[4];
    out_pkt->len = len;

    if (len > 0) {
        memcpy(out_pkt->payload, &frame[7], len);
    }

    return true;
}

static esp_err_t slave_send_error_resp(uint8_t cmd, uint8_t seq, link_resp_code_t code)
{
    link_resp_base_t resp = {
        .status = (uint8_t)code,
    };
    return uart_link_slave_send_packet(LINK_PKT_TYPE_RESP, cmd, seq, (const uint8_t *)&resp, sizeof(resp));
}

static esp_err_t slave_handle_ping(const link_packet_t *req)
{
    link_resp_base_t resp = {
        .status = LINK_RESP_OK,
    };
    return uart_link_slave_send_packet(LINK_PKT_TYPE_RESP, req->cmd, req->seq, (const uint8_t *)&resp, sizeof(resp));
}

static esp_err_t slave_handle_get_status(const link_packet_t *req)
{
    link_resp_status_t resp = {
        .status = LINK_RESP_OK,
        .is_playing = s_ops.is_playing ? (s_ops.is_playing() ? 1 : 0) : 0,
        .current_track = s_ops.get_current_track ? s_ops.get_current_track() : 0xFF,
        .sensor_ok = s_ops.get_sensor_ok ? (s_ops.get_sensor_ok() ? 1 : 0) : 0,
        .camera_ok = s_ops.trigger_camera ? 1 : 0,
        .distance_mm = s_ops.get_distance_mm ? s_ops.get_distance_mm() : 0,
    };

    return uart_link_slave_send_packet(LINK_PKT_TYPE_RESP, req->cmd, req->seq, (const uint8_t *)&resp, sizeof(resp));
}

static esp_err_t slave_handle_get_sensor_state(const link_packet_t *req)
{
    link_resp_sensor_t resp = {
        .status = LINK_RESP_OK,
        .valid = s_ops.get_sensor_ok ? (s_ops.get_sensor_ok() ? 1 : 0) : 0,
        .distance_mm = s_ops.get_distance_mm ? s_ops.get_distance_mm() : 0,
    };

    return uart_link_slave_send_packet(LINK_PKT_TYPE_RESP, req->cmd, req->seq, (const uint8_t *)&resp, sizeof(resp));
}

static esp_err_t slave_handle_stop_playback(const link_packet_t *req)
{
    if (!s_ops.stop_playback) {
        return slave_send_error_resp(req->cmd, req->seq, LINK_RESP_ERR_INTERNAL);
    }

    esp_err_t err = s_ops.stop_playback();
    link_resp_base_t resp = {
        .status = (err == ESP_OK) ? LINK_RESP_OK : LINK_RESP_ERR_INTERNAL,
    };

    return uart_link_slave_send_packet(LINK_PKT_TYPE_RESP, req->cmd, req->seq, (const uint8_t *)&resp, sizeof(resp));
}

static esp_err_t slave_handle_play_track(const link_packet_t *req)
{
    if (req->len < sizeof(link_req_play_track_t)) {
        return slave_send_error_resp(req->cmd, req->seq, LINK_RESP_ERR_BAD_PAYLOAD);
    }

    if (!s_ops.play_track || !s_ops.get_track_count) {
        return slave_send_error_resp(req->cmd, req->seq, LINK_RESP_ERR_INTERNAL);
    }

    const link_req_play_track_t *r = (const link_req_play_track_t *)req->payload;
    if (r->track_index >= s_ops.get_track_count()) {
        return slave_send_error_resp(req->cmd, req->seq, LINK_RESP_ERR_BAD_INDEX);
    }

    esp_err_t err = s_ops.play_track(r->track_index);

    link_resp_play_track_t resp = {
        .status = (err == ESP_OK) ? LINK_RESP_OK : LINK_RESP_ERR_INTERNAL,
        .current_track = (err == ESP_OK) ? r->track_index : 0xFF,
    };

    return uart_link_slave_send_packet(LINK_PKT_TYPE_RESP, req->cmd, req->seq, (const uint8_t *)&resp, sizeof(resp));
}

static esp_err_t slave_handle_get_track_list(const link_packet_t *req)
{
    (void)req;

    uint8_t payload[LINK_MAX_PAYLOAD];
    size_t pos = 0;

    payload[pos++] = LINK_RESP_OK;

    uint8_t count = 0;
    if (s_ops.get_track_count) {
        size_t total = s_ops.get_track_count();
        if (total > LINK_TRACK_MAX_COUNT) {
            total = LINK_TRACK_MAX_COUNT;
        }
        count = (uint8_t)total;
    }

    payload[pos++] = count;

    for (uint8_t i = 0; i < count; i++) {
        const char *name = s_ops.get_track_name ? s_ops.get_track_name(i) : NULL;
        if (name == NULL) {
            name = "unknown";
        }

        size_t len = strnlen(name, LINK_TRACK_NAME_MAX_LEN - 1);
        if (pos + 1 + len > LINK_MAX_PAYLOAD) {
            break;
        }

        payload[pos++] = (uint8_t)len;
        memcpy(&payload[pos], name, len);
        pos += len;
    }

    return uart_link_slave_send_packet(LINK_PKT_TYPE_RESP, LINK_CMD_GET_TRACK_LIST, req->seq, payload, (uint16_t)pos);
}

static esp_err_t slave_handle_trigger_camera(const link_packet_t *req)
{
    if (!s_ops.trigger_camera) {
        return slave_send_error_resp(req->cmd, req->seq, LINK_RESP_ERR_INTERNAL);
    }

    esp_err_t err = s_ops.trigger_camera();

    link_resp_base_t resp = {
        .status = (err == ESP_OK) ? LINK_RESP_OK : LINK_RESP_ERR_INTERNAL,
    };

    return uart_link_slave_send_packet(LINK_PKT_TYPE_RESP, req->cmd, req->seq, (const uint8_t *)&resp, sizeof(resp));
}

static void slave_dispatch_request(const link_packet_t *req)
{
    if (req->type != LINK_PKT_TYPE_REQ) {
        return;
    }

    switch (req->cmd) {
        case LINK_CMD_PING:
            slave_handle_ping(req);
            break;

        case LINK_CMD_GET_STATUS:
            slave_handle_get_status(req);
            break;

        case LINK_CMD_GET_TRACK_LIST:
            slave_handle_get_track_list(req);
            break;

        case LINK_CMD_PLAY_TRACK:
            slave_handle_play_track(req);
            break;

        case LINK_CMD_STOP_PLAYBACK:
            slave_handle_stop_playback(req);
            break;

        case LINK_CMD_GET_SENSOR_STATE:
            slave_handle_get_sensor_state(req);
            break;

        case LINK_CMD_TRIGGER_CAMERA:
            slave_handle_trigger_camera(req);
            break;

        default:
            slave_send_error_resp(req->cmd, req->seq, LINK_RESP_ERR_UNKNOWN_CMD);
            break;
    }
}

static void uart_link_slave_rx_task_fn(void *arg)
{
    (void)arg;

    uint8_t b = 0;
    uint8_t frame[LINK_MAX_FRAME_SIZE];
    size_t pos = 0;
    size_t expected_len = 0;

    while (1) {
        int n = uart_read_bytes(SLAVE_UART_NUM, &b, 1, pdMS_TO_TICKS(100));
        if (n <= 0) {
            continue;
        }

        if (pos == 0) {
            if (b != LINK_SOF1) {
                continue;
            }
            frame[pos++] = b;
            continue;
        }

        if (pos == 1) {
            if (b != LINK_SOF2) {
                pos = 0;
                continue;
            }
            frame[pos++] = b;
            continue;
        }

        frame[pos++] = b;

        if (pos == 7) {
            uint16_t payload_len = rd_le16(&frame[5]);
            if (payload_len > LINK_MAX_PAYLOAD) {
                pos = 0;
                expected_len = 0;
                continue;
            }
            expected_len = 7 + payload_len + 2;
        }

        if (expected_len > 0 && pos == expected_len) {
            link_packet_t pkt;
            if (uart_link_slave_parse_frame(frame, expected_len, &pkt)) {
                slave_dispatch_request(&pkt);
            } else {
                ESP_LOGW(TAG, "Bad frame");
            }

            pos = 0;
            expected_len = 0;
        }

        if (pos >= sizeof(frame)) {
            pos = 0;
            expected_len = 0;
        }
    }
}

esp_err_t uart_link_slave_init(const uart_link_slave_ops_t *ops)
{
    if (ops == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&s_ops, 0, sizeof(s_ops));
    s_ops = *ops;

    uart_config_t cfg = {
        .baud_rate = SLAVE_UART_BAUDRATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_RETURN_ON_ERROR(uart_driver_install(SLAVE_UART_NUM, SLAVE_UART_RX_BUF_SIZE, SLAVE_UART_TX_BUF_SIZE, 0, NULL, 0), TAG, "uart_driver_install failed");
    ESP_RETURN_ON_ERROR(uart_param_config(SLAVE_UART_NUM, &cfg), TAG, "uart_param_config failed");
    ESP_RETURN_ON_ERROR(uart_set_pin(SLAVE_UART_NUM, SLAVE_UART_TX_GPIO, SLAVE_UART_RX_GPIO, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), TAG, "uart_set_pin failed");

    BaseType_t ok = xTaskCreate(uart_link_slave_rx_task_fn, "uart_slave_rx", SLAVE_UART_TASK_STACK, NULL, SLAVE_UART_TASK_PRIO, &s_slave_rx_task);
    if (ok != pdPASS) {
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Slave UART initialized, TX=%d RX=%d baud=%d", SLAVE_UART_TX_GPIO, SLAVE_UART_RX_GPIO, SLAVE_UART_BAUDRATE);
    return ESP_OK;
}