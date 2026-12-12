// main/agent_sfx.c —— 用 ES8311/I2S 播放短提示音；独立任务，不阻塞 LVGL。
#include "agent_sfx.h"

#include "bsp_audio.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static const char *TAG = "agent_sfx";

#define SFX_RATE 16000
#define SFX_CHUNK 128
#define SFX_AMPLITUDE 7000
#define SFX_VOLUME 50
#define SFX_STOP ((agent_sfx_t)0xFF)

static QueueHandle_t s_queue;
static TaskHandle_t s_task;
static volatile bool s_run;

static void play_note(uint32_t hz, uint32_t ms)
{
    const int total = (int)((uint64_t)SFX_RATE * ms / 1000);
    const int fade = SFX_RATE / 100;  // 10 ms
    int done = 0;
    int16_t buffer[SFX_CHUNK];

    ESP_LOGD(TAG, "note %lu Hz %lu ms", (unsigned long)hz, (unsigned long)ms);
    while (done < total && s_run) {
        int count = total - done;
        if (count > SFX_CHUNK) count = SFX_CHUNK;

        for (int i = 0; i < count; ++i) {
            int index = done + i;
            float phase = (float)(hz * index % SFX_RATE) / (float)SFX_RATE;
            float fade_gain = 1.0f;
            if (index < fade) fade_gain = (float)index / (float)fade;
            if (total - index < fade) fade_gain = (float)(total - index) / (float)fade;
            buffer[i] = (int16_t)(sinf(phase * 6.2831853f) * SFX_AMPLITUDE * fade_gain);
        }

        if (bsp_audio_write(buffer, (size_t)count * sizeof(int16_t)) != ESP_OK) {
            ESP_LOGW(TAG, "audio write failed");
            return;
        }
        done += count;
    }
}

static void play_sequence(agent_sfx_t sound)
{
    switch (sound) {
    case AGENT_SFX_READY:
        play_note(660, 80);
        play_note(880, 120);
        break;
    case AGENT_SFX_RUNNING:
        play_note(440, 70);
        play_note(660, 110);
        break;
    case AGENT_SFX_DONE:
        play_note(880, 110);
        vTaskDelay(pdMS_TO_TICKS(45));
        play_note(1174, 110);
        vTaskDelay(pdMS_TO_TICKS(45));
        play_note(1568, 180);
        break;
    case AGENT_SFX_ERROR:
        play_note(330, 140);
        play_note(220, 220);
        break;
    case AGENT_SFX_NOTIFY:
        play_note(1046, 70);
        play_note(1318, 110);
        break;
    default:
        break;
    }
}

static void sfx_task(void *arg)
{
    (void)arg;
    bool audio_ready = bsp_audio_init() == ESP_OK;
    if (audio_ready) {
        audio_ready = bsp_audio_set_format(SFX_RATE, 16, 1) == ESP_OK;
        if (audio_ready) bsp_audio_set_volume(SFX_VOLUME);
    }
    if (!audio_ready) ESP_LOGW(TAG, "audio unavailable; sounds disabled");
    else ESP_LOGI(TAG, "audio ready, volume=%d", SFX_VOLUME);

    for (;;) {
        agent_sfx_t sound;
        if (xQueueReceive(s_queue, &sound, portMAX_DELAY) != pdTRUE) continue;
        if (!s_run || sound == SFX_STOP) break;
        ESP_LOGD(TAG, "sound %d", (int)sound);
        if (audio_ready) play_sequence(sound);
    }

    s_task = NULL;
    vTaskDelete(NULL);
}

void agent_sfx_start(void)
{
    if (s_task) return;
    if (!s_queue) {
        s_queue = xQueueCreate(4, sizeof(agent_sfx_t));
        if (!s_queue) return;
    }
    s_run = true;
    if (xTaskCreate(sfx_task, "agent_sfx", 4096, NULL, 4, &s_task) != pdPASS) {
        s_run = false;
        s_task = NULL;
        vQueueDelete(s_queue);
        s_queue = NULL;
    }
}

void agent_sfx_stop(void)
{
    if (!s_task) return;
    s_run = false;
    if (s_queue) {
        agent_sfx_t stop = SFX_STOP;
        (void)xQueueSend(s_queue, &stop, 0);
    }
    for (int i = 0; i < 50 && s_task != NULL; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_task != NULL) {
        vTaskDelete(s_task);
        s_task = NULL;
    }
    if (s_queue) {
        vQueueDelete(s_queue);
        s_queue = NULL;
    }
}

void agent_sfx_play(agent_sfx_t sound)
{
    if (!s_queue || !s_run) return;
    (void)xQueueSend(s_queue, &sound, 0);
}
