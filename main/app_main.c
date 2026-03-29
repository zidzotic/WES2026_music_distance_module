/**
* @file main.c
*
* @brief UART slave audio player from embedded WAV assets over I2S to MAX98357A
*/

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "esp_log.h"
#include "esp_err.h"
#include "esp_check.h"
#include "driver/i2s_std.h"

#include "hcsr04.h"

#include "uart_link_slave.h"

static const char *TAG = "SLAVE_AUDIO";

/* MAX98357A connections */
#define I2S_BCLK_GPIO   GPIO_NUM_19
#define I2S_WS_GPIO     GPIO_NUM_14
#define I2S_DOUT_GPIO   GPIO_NUM_20


#define HCSR04_NEAR_THRESHOLD_CM 20U
#define HCSR04_CLEAR_THRESHOLD_CM 25U



#define WAV_CHUNK_BYTES         1024
#define MONO_TO_STEREO_SAMPLES  256

extern const uint8_t melody_wav_start[]  asm("_binary_melody1_wav_start");
extern const uint8_t melody_wav_end[]    asm("_binary_melody1_wav_end");

extern const uint8_t melody2_wav_start[] asm("_binary_melody2_wav_start");
extern const uint8_t melody2_wav_end[]   asm("_binary_melody2_wav_end");

extern const uint8_t melody3_wav_start[] asm("_binary_melody3_wav_start");
extern const uint8_t melody3_wav_end[]   asm("_binary_melody3_wav_end");

typedef struct {
    const char *name;
    const uint8_t *start;
    const uint8_t *end;
} embedded_track_t;

typedef struct {
    uint16_t audio_format;
    uint16_t num_channels;
    uint32_t sample_rate;
    uint16_t bits_per_sample;
    const uint8_t *data_ptr;
    size_t data_size;
} wav_info_t;

static const embedded_track_t s_tracks[] = {
    { "melody1",  melody_wav_start,  melody_wav_end  },
    { "melody2", melody2_wav_start, melody2_wav_end },
    { "melody3", melody3_wav_start, melody3_wav_end },
};

#define TRACK_COUNT (sizeof(s_tracks) / sizeof(s_tracks[0]))

static i2s_chan_handle_t s_tx_chan = NULL;
static uint32_t s_current_sample_rate = 0;

static TaskHandle_t s_play_task = NULL;
static volatile bool s_stop_requested = false;
static volatile bool s_is_playing = false;
static uint8_t s_current_track = 0xFF;

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static esp_err_t parse_wav(const uint8_t *wav, size_t wav_size, wav_info_t *info)
{
    if (wav == NULL || info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (wav_size < 44) {
        ESP_LOGE(TAG, "WAV too small");
        return ESP_FAIL;
    }

    if (memcmp(wav, "RIFF", 4) != 0 || memcmp(wav + 8, "WAVE", 4) != 0) {
        ESP_LOGE(TAG, "Not a valid RIFF/WAVE file");
        return ESP_FAIL;
    }

    memset(info, 0, sizeof(*info));

    size_t offset = 12;
    bool fmt_found = false;
    bool data_found = false;

    while (offset + 8 <= wav_size) {
        const uint8_t *chunk = wav + offset;
        uint32_t chunk_size = rd_le32(chunk + 4);
        const uint8_t *chunk_data = chunk + 8;

        if (memcmp(chunk, "fmt ", 4) == 0) {
            if (chunk_size < 16 || offset + 8 + chunk_size > wav_size) {
                ESP_LOGE(TAG, "Invalid fmt chunk");
                return ESP_FAIL;
            }

            info->audio_format = rd_le16(chunk_data + 0);
            info->num_channels = rd_le16(chunk_data + 2);
            info->sample_rate = rd_le32(chunk_data + 4);
            info->bits_per_sample = rd_le16(chunk_data + 14);
            fmt_found = true;
        } else if (memcmp(chunk, "data", 4) == 0) {
            if (offset + 8 + chunk_size > wav_size) {
                ESP_LOGE(TAG, "Invalid data chunk");
                return ESP_FAIL;
            }

            info->data_ptr = chunk_data;
            info->data_size = chunk_size;
            data_found = true;
        }

        size_t step = 8 + chunk_size;
        if (chunk_size & 1) {
            step++;
        }

        offset += step;
    }

    if (!fmt_found) {
        ESP_LOGE(TAG, "fmt chunk not found");
        return ESP_FAIL;
    }

    if (!data_found) {
        ESP_LOGE(TAG, "data chunk not found");
        return ESP_FAIL;
    }

    if (info->audio_format != 1) {
        ESP_LOGE(TAG, "Unsupported WAV format: %u (only PCM=1 supported)", info->audio_format);
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (info->bits_per_sample != 16) {
        ESP_LOGE(TAG, "Unsupported bits_per_sample: %u (only 16-bit supported)", info->bits_per_sample);
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (info->num_channels != 1 && info->num_channels != 2) {
        ESP_LOGE(TAG, "Unsupported channels: %u (only mono/stereo supported)", info->num_channels);
        return ESP_ERR_NOT_SUPPORTED;
    }

    ESP_LOGI(TAG, "WAV ok: format=%u channels=%u rate=%lu bits=%u data=%u",
             info->audio_format,
             info->num_channels,
             (unsigned long)info->sample_rate,
             info->bits_per_sample,
             (unsigned)info->data_size);

    return ESP_OK;
}

static esp_err_t i2s_tx_deinit(void)
{
    if (s_tx_chan) {
        esp_err_t err = i2s_channel_disable(s_tx_chan);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            return err;
        }

        err = i2s_del_channel(s_tx_chan);
        if (err != ESP_OK) {
            return err;
        }

        s_tx_chan = NULL;
    }

    s_current_sample_rate = 0;
    return ESP_OK;
}

static esp_err_t i2s_tx_init(uint32_t sample_rate)
{
    i2s_chan_config_t tx_chan_cfg = {
        .id = I2S_NUM_AUTO,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 8,
        .dma_frame_num = 256,
        .auto_clear = true,
    };

    ESP_RETURN_ON_ERROR(i2s_new_channel(&tx_chan_cfg, &s_tx_chan, NULL), TAG, "i2s_new_channel failed");

    i2s_std_config_t tx_std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = I2S_BCLK_GPIO,
            .ws = I2S_WS_GPIO,
            .dout = I2S_DOUT_GPIO,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };

    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx_chan, &tx_std_cfg), TAG, "i2s_channel_init_std_mode failed");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx_chan), TAG, "i2s_channel_enable failed");

    s_current_sample_rate = sample_rate;
    return ESP_OK;
}

static esp_err_t ensure_i2s_for_wav(const wav_info_t *info)
{
    if (info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_tx_chan && s_current_sample_rate == info->sample_rate) {
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Reconfiguring I2S for %lu Hz", (unsigned long)info->sample_rate);
    ESP_RETURN_ON_ERROR(i2s_tx_deinit(), TAG, "i2s_tx_deinit failed");
    ESP_RETURN_ON_ERROR(i2s_tx_init(info->sample_rate), TAG, "i2s_tx_init failed");

    return ESP_OK;
}

static esp_err_t play_pcm_stereo_16(const uint8_t *data, size_t size)
{
    size_t offset = 0;

    while (offset < size && !s_stop_requested) {
        size_t to_write = (size - offset > WAV_CHUNK_BYTES) ? WAV_CHUNK_BYTES : (size - offset);
        size_t chunk_offset = 0;

        while (chunk_offset < to_write && !s_stop_requested) {
            size_t bytes_written = 0;
            esp_err_t err = i2s_channel_write(s_tx_chan, data + offset + chunk_offset, to_write - chunk_offset, &bytes_written, portMAX_DELAY);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "i2s_channel_write failed: %s", esp_err_to_name(err));
                return err;
            }
            chunk_offset += bytes_written;
        }

        offset += to_write;
    }

    return ESP_OK;
}

static esp_err_t play_pcm_mono_16_as_stereo(const uint8_t *data, size_t size)
{
    if ((size & 1) != 0) {
        ESP_LOGW(TAG, "Mono PCM size is odd, truncating last byte");
        size--;
    }

    int16_t *stereo_buf = calloc(MONO_TO_STEREO_SAMPLES * 2, sizeof(int16_t));
    if (!stereo_buf) {
        ESP_LOGE(TAG, "Failed to allocate mono->stereo buffer");
        return ESP_ERR_NO_MEM;
    }

    size_t sample_offset = 0;
    size_t total_samples = size / 2;
    const int16_t *mono = (const int16_t *)data;

    while (sample_offset < total_samples && !s_stop_requested) {
        size_t n = total_samples - sample_offset;
        if (n > MONO_TO_STEREO_SAMPLES) {
            n = MONO_TO_STEREO_SAMPLES;
        }

        for (size_t i = 0; i < n; i++) {
            int16_t s = mono[sample_offset + i];
            stereo_buf[2 * i + 0] = s;
            stereo_buf[2 * i + 1] = s;
        }

        size_t total_bytes = n * 2 * sizeof(int16_t);
        size_t offset = 0;

        while (offset < total_bytes && !s_stop_requested) {
            size_t bytes_written = 0;
            esp_err_t err = i2s_channel_write(s_tx_chan, ((const uint8_t *)stereo_buf) + offset, total_bytes - offset, &bytes_written, portMAX_DELAY);
            if (err != ESP_OK) {
                free(stereo_buf);
                ESP_LOGE(TAG, "i2s_channel_write failed: %s", esp_err_to_name(err));
                return err;
            }
            offset += bytes_written;
        }

        sample_offset += n;
    }

    free(stereo_buf);
    return ESP_OK;
}

static esp_err_t play_embedded_wav_by_index(size_t index)
{
    if (index >= TRACK_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }

    const uint8_t *wav = s_tracks[index].start;
    size_t wav_size = (size_t)(s_tracks[index].end - s_tracks[index].start);

    wav_info_t info;
    ESP_RETURN_ON_ERROR(parse_wav(wav, wav_size, &info), TAG, "parse_wav failed");
    ESP_RETURN_ON_ERROR(ensure_i2s_for_wav(&info), TAG, "ensure_i2s_for_wav failed");

    ESP_LOGI(TAG, "Playing track %u: %s", (unsigned)index, s_tracks[index].name);

    if (info.num_channels == 2) {
        return play_pcm_stereo_16(info.data_ptr, info.data_size);
    } else {
        return play_pcm_mono_16_as_stereo(info.data_ptr, info.data_size);
    }
}

static void play_task(void *arg)
{
    size_t index = (size_t)arg;

    s_is_playing = true;
    s_stop_requested = false;
    s_current_track = (uint8_t)index;

    esp_err_t err = play_embedded_wav_by_index(index);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Playback failed: %s", esp_err_to_name(err));
    }

    s_is_playing = false;
    s_stop_requested = false;
    s_play_task = NULL;
    vTaskDelete(NULL);
}

/* uart_link_slave callbacks */

static size_t my_get_track_count(void)
{
    return TRACK_COUNT;
}

static const char *my_get_track_name(size_t index)
{
    if (index >= TRACK_COUNT) {
        return NULL;
    }
    return s_tracks[index].name;
}

static esp_err_t my_play_track(size_t index)
{
    if (index >= TRACK_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_play_task != NULL) {
        s_stop_requested = true;
        while (s_play_task != NULL) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    BaseType_t ok = xTaskCreate(play_task, "play_task", 6144, (void *)index, 5, &s_play_task);
    return (ok == pdPASS) ? ESP_OK : ESP_FAIL;
}

static esp_err_t my_stop_playback(void)
{
    s_stop_requested = true;
    while (s_play_task != NULL) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_OK;
}

static bool my_is_playing(void)
{
    return s_is_playing;
}

static uint8_t my_get_current_track(void)
{
    return s_current_track;
}





static volatile bool s_sensor_ok = false;
static volatile uint16_t s_distance_mm = 0;

static void refresh_distance_measurement(void)
{
    uint32_t distance_cm = 0;
    esp_err_t err = hcsr04_read_cm(&distance_cm);

    if (err == ESP_OK) {
        uint32_t distance_mm = distance_cm * 10U;
        if (distance_mm > 0xFFFF) {
            distance_mm = 0xFFFF;
        }

        s_distance_mm = (uint16_t)distance_mm;
        s_sensor_ok = true;
    } else {
        ESP_LOGW(TAG, "HC-SR04 read failed: %s", esp_err_to_name(err));
        s_sensor_ok = false;
    }
}

static bool my_get_sensor_ok(void)
{
    refresh_distance_measurement();
    return s_sensor_ok;
}

static uint16_t my_get_distance_mm(void)
{
    return s_distance_mm;
}


static esp_err_t my_trigger_camera(void)
{
    ESP_LOGI(TAG, "Camera trigger requested");
    return ESP_OK;
}


void app_main(void)
{

    ESP_ERROR_CHECK(hcsr04_init(HCSR04_TRIG_GPIO, HCSR04_ECHO_GPIO));

    uart_link_slave_ops_t ops = {
        .get_track_count = my_get_track_count,
        .get_track_name = my_get_track_name,
        .play_track = my_play_track,
        .stop_playback = my_stop_playback,
        .is_playing = my_is_playing,
        .get_current_track = my_get_current_track,
        .get_sensor_ok = my_get_sensor_ok,
        .get_distance_mm = my_get_distance_mm,
        .trigger_camera = my_trigger_camera,
    };

    ESP_ERROR_CHECK(uart_link_slave_init(&ops));

    

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}