#include "jetkvm_microphone.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_opus_dec.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/message_buffer.h"
#include "freertos/task.h"
#include "jetkvm_memory_policy.h"
#include "microphone_timing.h"
#include "tusb.h"

#define SAMPLE_RATE 48000
#define SAMPLES_PER_MS (SAMPLE_RATE / 1000)
#define PACKET_MAX_BYTES 1275
/* The longest Opus packet is 120 ms. */
#define PACKET_MAX_SAMPLES (120 * SAMPLES_PER_MS)
/* The time of the packet's first sample, then the time the packet came. */
#define PACKET_HEADER_BYTES (2 * sizeof(uint32_t))
#define QUEUE_BYTES (8 * 1024)
#define STACK_BYTES (64 * 1024)

/* Decoded samples wait in a ring for the USB interrupt, which takes six of
 * them each microframe (48 each frame at full speed). A browser sends 20 ms
 * packets, so the level is a sawtooth of 960 samples around its mean. The
 * mean is held at the target. The stream starts at the top of the sawtooth.
 * More than the limit is a burst after a stall; it is dropped down to the
 * target, because the host must not hear the browser later and later. */
#define RING_SAMPLES 16384U
#define START_MARGIN_SAMPLES 480U
#define LIMIT_MARGIN_SAMPLES (80U * SAMPLES_PER_MS)
#define USB_PACKET_MAX_SAMPLES 49U

/* The browser's sample clock is not the host's. The endpoint is
 * asynchronous, so the number of samples in the USB packets sets the rate,
 * and the host follows. Each second the pace moves in proportion to the
 * distance of the mean level from the target: 4 ppm for each sample takes
 * 1/(48000 * 4e-6) = 5 s to remove a difference, and a constant clock
 * difference of 200 ppm leaves the level 50 samples (1 ms) off. */
#define PACE_WINDOW_US (1000 * 1000)
#define PACE_PPM_PER_SAMPLE 4
#define PACE_MAX_PPM 5000

static TaskHandle_t s_task;
static MessageBufferHandle_t s_packets;
static void *s_decoder;
static int16_t *s_ring;
static int16_t *s_pcm;
static uint8_t *s_received;
/* The caller of jetkvm_microphone_push() builds its queue item here. */
static uint8_t *s_pushed;

static volatile bool s_usb_ready;
static volatile uint8_t s_interface;
static volatile bool s_listening;
/* Set with a new stream: the task resets the decoder, the interrupt forgets
 * the samples that wait. */
static bool s_restart;
static bool s_flush;

/* The task owns the write index, the USB interrupt the read index. */
static uint32_t s_write;
static volatile uint32_t s_read;
static volatile bool s_playing;
static uint32_t s_target = MICROPHONE_TARGET_START_MS * SAMPLES_PER_MS;
/* Samples for each USB packet in 16.16, and the fraction carried over. */
static uint32_t s_nominal_samples;
static uint32_t s_step;
static uint32_t s_pace;

static portMUX_TYPE s_level_lock = portMUX_INITIALIZER_UNLOCKED;
static uint64_t s_level_sum;
static uint32_t s_level_count;

static jetkvm_microphone_stats_t s_stats;

static void count(uint32_t *counter, uint32_t amount)
{
    __atomic_fetch_add(counter, amount, __ATOMIC_RELAXED);
}

bool tud_audio_tx_done_isr(uint8_t rhport, uint16_t sent, uint8_t function,
                           uint8_t endpoint, uint8_t alternate)
{
    (void)rhport;
    (void)sent;
    (void)function;
    (void)endpoint;
    if (alternate == 0 || !s_ring) {
        return true;
    }
    s_pace += __atomic_load_n(&s_step, __ATOMIC_RELAXED);
    uint32_t samples = s_pace >> 16;
    s_pace &= 0xffffU;
    if (samples > USB_PACKET_MAX_SAMPLES) {
        samples = USB_PACKET_MAX_SAMPLES;
    }

    const uint32_t write = __atomic_load_n(&s_write, __ATOMIC_ACQUIRE);
    uint32_t read = s_read;
    if (__atomic_exchange_n(&s_flush, false, __ATOMIC_RELAXED)) {
        read = write;
        s_playing = false;
    }
    const uint32_t target = __atomic_load_n(&s_target, __ATOMIC_RELAXED);
    uint32_t level = write - read;
    if (level > target + LIMIT_MARGIN_SAMPLES) {
        count(&s_stats.skipped_samples, level - target);
        read = write - target;
        level = target;
    }
    if (!s_playing && level >= target + START_MARGIN_SAMPLES) {
        s_playing = true;
    } else if (s_playing && level < samples) {
        s_playing = false;
        count(&s_stats.underruns, 1);
    }

    int16_t packet[USB_PACKET_MAX_SAMPLES];
    if (s_playing) {
        const uint32_t at = read % RING_SAMPLES;
        const uint32_t first = samples < RING_SAMPLES - at ?
                                   samples : RING_SAMPLES - at;
        memcpy(packet, s_ring + at, first * sizeof(int16_t));
        memcpy(packet + first, s_ring, (samples - first) * sizeof(int16_t));
        read += samples;
        portENTER_CRITICAL_ISR(&s_level_lock);
        s_level_sum += level;
        ++s_level_count;
        portEXIT_CRITICAL_ISR(&s_level_lock);
    } else {
        memset(packet, 0, samples * sizeof(int16_t));
    }
    s_read = read;
    tud_audio_write(packet, (uint16_t)(samples * sizeof(int16_t)));
    return true;
}

/* `samples` NULL: silence. */
static void ring_write(const int16_t *samples, uint32_t count_samples)
{
    const uint32_t write = s_write;
    if (count_samples > RING_SAMPLES - (write - s_read)) {
        return;
    }
    const uint32_t at = write % RING_SAMPLES;
    const uint32_t first = count_samples < RING_SAMPLES - at ?
                               count_samples : RING_SAMPLES - at;
    if (samples) {
        memcpy(s_ring + at, samples, first * sizeof(int16_t));
        memcpy(s_ring, samples + first,
               (count_samples - first) * sizeof(int16_t));
    } else {
        memset(s_ring + at, 0, first * sizeof(int16_t));
        memset(s_ring, 0, (count_samples - first) * sizeof(int16_t));
    }
    __atomic_store_n(&s_write, write + count_samples, __ATOMIC_RELEASE);
}

static void update_pace(void)
{
    portENTER_CRITICAL(&s_level_lock);
    const uint64_t sum = s_level_sum;
    const uint32_t packets = s_level_count;
    s_level_sum = 0;
    s_level_count = 0;
    portEXIT_CRITICAL(&s_level_lock);
    const uint32_t nominal = s_nominal_samples;
    /* Without samples for most of the window, its mean says nothing. */
    if (nominal == 0 || packets < SAMPLE_RATE / nominal / 2U) {
        return;
    }
    const int32_t mean = (int32_t)(sum / packets);
    int32_t ppm = (mean - (int32_t)__atomic_load_n(&s_target,
                                                   __ATOMIC_RELAXED)) *
                  PACE_PPM_PER_SAMPLE;
    if (ppm > PACE_MAX_PPM) {
        ppm = PACE_MAX_PPM;
    } else if (ppm < -PACE_MAX_PPM) {
        ppm = -PACE_MAX_PPM;
    }
    const int64_t step = (int64_t)nominal << 16;
    __atomic_store_n(&s_step, (uint32_t)(step + step * ppm / 1000000),
                     __ATOMIC_RELAXED);
    __atomic_store_n(&s_stats.queued_samples, (uint32_t)mean,
                     __ATOMIC_RELAXED);
    __atomic_store_n(&s_stats.pace_ppm, ppm, __ATOMIC_RELAXED);
}

static void microphone_task(void *arg)
{
    (void)arg;
    microphone_timing_t timing = {0};
    int64_t window_at = esp_timer_get_time();
    for (;;) {
        const size_t received = xMessageBufferReceive(
            s_packets, s_received, PACKET_HEADER_BYTES + PACKET_MAX_BYTES,
            portMAX_DELAY);
        if (received <= PACKET_HEADER_BYTES) {
            continue;
        }
        if (!s_listening) {
            timing.continuous = false;
            continue;
        }
        if (__atomic_exchange_n(&s_restart, false, __ATOMIC_RELAXED)) {
            esp_opus_dec_reset(s_decoder);
            timing.continuous = false;
        }
        uint32_t pts;
        uint32_t came_ms;
        memcpy(&pts, s_received, sizeof(pts));
        memcpy(&came_ms, s_received + sizeof(pts), sizeof(came_ms));
        uint32_t silence_ms = 0;
        switch (microphone_timing_place(&timing, pts, &silence_ms)) {
        case MICROPHONE_PACKET_LATE:
            continue;
        case MICROPHONE_PACKET_NEW_START:
            esp_opus_dec_reset(s_decoder);
            break;
        case MICROPHONE_PACKET_NEXT:
            break;
        }
        esp_audio_dec_in_raw_t raw = {
            .buffer = s_received + PACKET_HEADER_BYTES,
            .len = (uint32_t)(received - PACKET_HEADER_BYTES),
        };
        esp_audio_dec_out_frame_t frame = {
            .buffer = (uint8_t *)s_pcm,
            .len = PACKET_MAX_SAMPLES * sizeof(int16_t),
        };
        esp_audio_dec_info_t info = {0};
        if (esp_opus_dec_decode(s_decoder, &raw, &frame, &info) !=
                ESP_AUDIO_ERR_OK || frame.decoded_size == 0) {
            count(&s_stats.decode_errors, 1);
            timing.continuous = false;
            continue;
        }
        const uint32_t samples = frame.decoded_size / sizeof(int16_t);
        if (silence_ms != 0) {
            ring_write(NULL, silence_ms * SAMPLES_PER_MS);
            count(&s_stats.concealed_samples, silence_ms * SAMPLES_PER_MS);
        }
        ring_write(s_pcm, samples);
        const uint32_t target_ms = microphone_timing_add(
            &timing, pts, came_ms, samples / SAMPLES_PER_MS);
        __atomic_store_n(&s_target, target_ms * SAMPLES_PER_MS,
                         __ATOMIC_RELAXED);

        const int64_t now = esp_timer_get_time();
        if (now - window_at >= PACE_WINDOW_US) {
            window_at = now;
            update_pace();
        }
    }
}

esp_err_t jetkvm_microphone_prepare_usb(void)
{
    if (s_task) {
        return ESP_OK;
    }
    jetkvm_memory_policy_reservation_t reservation = {0};
    const jetkvm_memory_policy_request_t request = {
        .internal_bytes = 8192,
        .psram_bytes = 256 * 1024,
        .psram_largest_block = STACK_BYTES,
    };
    if (!jetkvm_memory_policy_reserve("USB microphone", &request,
                                      &reservation)) {
        return ESP_ERR_NO_MEM;
    }
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    esp_opus_dec_cfg_t config = ESP_OPUS_DEC_CONFIG_DEFAULT();
    config.sample_rate = SAMPLE_RATE;
    config.channel = 1;
    esp_err_t error = ESP_ERR_NO_MEM;
    if (esp_opus_dec_open(&config, sizeof(config), &s_decoder) !=
        ESP_AUDIO_ERR_OK) {
        s_decoder = NULL;
        goto done;
    }
    s_ring = heap_caps_calloc(RING_SAMPLES, sizeof(int16_t), caps);
    s_pcm = heap_caps_malloc(PACKET_MAX_SAMPLES * sizeof(int16_t), caps);
    s_received = heap_caps_malloc(PACKET_HEADER_BYTES + PACKET_MAX_BYTES, caps);
    s_pushed = heap_caps_malloc(PACKET_HEADER_BYTES + PACKET_MAX_BYTES, caps);
    s_packets = xMessageBufferCreateWithCaps(QUEUE_BYTES, caps);
    if (!s_ring || !s_pcm || !s_received || !s_pushed || !s_packets) {
        goto done;
    }
    /* Keep the microphone decoder on CPU0 at priority 6: above HTTP/TinyUSB,
     * below HID bridge (7) and TCP/IP (18) so camera+mic+audio keeps low HID latency. */
    if (xTaskCreatePinnedToCoreWithCaps(microphone_task, "usb_microphone",
                                        STACK_BYTES, NULL, 6, &s_task, 0,
                                        caps) != pdPASS) {
        s_task = NULL;
        goto done;
    }
    error = ESP_OK;
done:
    if (error != ESP_OK) {
        if (s_decoder) {
            esp_opus_dec_close(s_decoder);
        }
        if (s_packets) {
            vMessageBufferDeleteWithCaps(s_packets);
        }
        heap_caps_free(s_ring);
        heap_caps_free(s_pcm);
        heap_caps_free(s_received);
        heap_caps_free(s_pushed);
        s_decoder = NULL;
        s_packets = NULL;
        s_ring = s_pcm = NULL;
        s_received = s_pushed = NULL;
    }
    jetkvm_memory_policy_release(&reservation);
    return error;
}

void jetkvm_microphone_usb_ready(bool ready, uint8_t stream_interface)
{
    s_listening = false;
    s_interface = stream_interface;
    s_usb_ready = ready && s_task;
}

bool jetkvm_microphone_set_interface(uint8_t stream_interface, bool streaming)
{
    if (!s_usb_ready || stream_interface != s_interface) {
        return false;
    }
    if (streaming) {
        s_nominal_samples =
            tud_speed_get() == TUSB_SPEED_HIGH ? SAMPLE_RATE / 8000U :
                                                 SAMPLE_RATE / 1000U;
        __atomic_store_n(&s_step, s_nominal_samples << 16, __ATOMIC_RELAXED);
        __atomic_store_n(&s_stats.pace_ppm, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&s_stats.queued_samples, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&s_restart, true, __ATOMIC_RELAXED);
        __atomic_store_n(&s_flush, true, __ATOMIC_RELAXED);
    }
    s_listening = streaming;
    return true;
}

void jetkvm_microphone_stream_stopped(void)
{
    s_listening = false;
}

void jetkvm_microphone_push(const uint8_t *packet, size_t size,
                            uint32_t pts_ms)
{
    if (!s_usb_ready || !s_listening || size == 0 ||
        size > PACKET_MAX_BYTES) {
        return;
    }
    count(&s_stats.received_packets, 1);
    const uint32_t came_ms = (uint32_t)(esp_timer_get_time() / 1000);
    memcpy(s_pushed, &pts_ms, sizeof(pts_ms));
    memcpy(s_pushed + sizeof(pts_ms), &came_ms, sizeof(came_ms));
    memcpy(s_pushed + PACKET_HEADER_BYTES, packet, size);
    if (xMessageBufferSend(s_packets, s_pushed, PACKET_HEADER_BYTES + size,
                           0) == 0) {
        count(&s_stats.dropped_packets, 1);
    }
}

void jetkvm_microphone_get_stats(jetkvm_microphone_stats_t *stats)
{
    *stats = s_stats;
    stats->usb_ready = s_usb_ready;
    stats->listening = s_listening;
    stats->playing = s_listening && s_playing;
}
