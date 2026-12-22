#include "../../jetkvm_camera.c"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>

#define POLL_US 10000

static pthread_mutex_t turn_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turn_changed = PTHREAD_COND_INITIALIZER;
static bool task_turn;
static unsigned passes;
static size_t held;
static unsigned refusals;
static bool policy_refuses, host_streams;
static bool locked;
static int64_t now_us;
static const uint8_t *usb_frame;
static size_t usb_frame_size;

static void set_turn(bool task)
{
    pthread_mutex_lock(&turn_lock);
    task_turn = task;
    pthread_cond_broadcast(&turn_changed);
    pthread_mutex_unlock(&turn_lock);
}

static void wait_for_turn(bool task)
{
    pthread_mutex_lock(&turn_lock);
    while (task_turn != task) {
        pthread_cond_wait(&turn_changed, &turn_lock);
    }
    pthread_mutex_unlock(&turn_lock);
}

SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (SemaphoreHandle_t)&locked; }
void xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticks)
{
    (void)mutex, (void)ticks;
    assert(!locked);
    locked = true;
}
void xSemaphoreGive(SemaphoreHandle_t mutex) { (void)mutex; assert(locked); locked = false; }
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks)
{
    (void)clear, (void)ticks;
    if (passes == 0) {
        set_turn(false);
        wait_for_turn(true);
    }
    --passes;
    now_us += POLL_US;
    return 1;
}
void xTaskNotifyGive(TaskHandle_t task) { assert(task); }
BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*run)(void *), const char *name,
                                           uint32_t stack, void *arg, unsigned priority,
                                           TaskHandle_t *task, int core, uint32_t caps)
{
    (void)run, (void)name, (void)stack, (void)arg, (void)priority, (void)core, (void)caps;
    *task = (TaskHandle_t)&passes;
    return pdPASS;
}

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    assert(caps & MALLOC_CAP_SPIRAM);
    held += size;
    return malloc(size);
}
void heap_caps_free(void *block)
{
    if (block) {
        assert(block != usb_frame);
        held -= JETKVM_CAMERA_FRAME_MAX_BYTES;
    }
    free(block);
}
int64_t esp_timer_get_time(void) { return now_us; }
bool jetkvm_memory_policy_reserve(const char *owner,
                                  const jetkvm_memory_policy_request_t *request,
                                  jetkvm_memory_policy_reservation_t *reservation)
{
    (void)owner, (void)request;
    refusals += policy_refuses;
    reservation->active = !policy_refuses;
    return !policy_refuses;
}
void jetkvm_memory_policy_release(jetkvm_memory_policy_reservation_t *reservation)
{
    reservation->active = false;
}
int tud_speed_get(void) { return TUSB_SPEED_HIGH; }
bool tud_video_n_streaming(uint_fast8_t control, uint_fast8_t stream)
{
    (void)control, (void)stream;
    return host_streams;
}
bool tud_video_n_frame_xfer(uint_fast8_t control, uint_fast8_t stream,
                            void *buffer, size_t size)
{
    (void)control, (void)stream;
    assert(host_streams && !usb_frame);
    usb_frame = buffer;
    usb_frame_size = size;
    return true;
}

static void *run_camera_task(void *arg)
{
    wait_for_turn(true);
    camera_task(arg);
    return NULL;
}

static void run_task(unsigned count)
{
    passes = count;
    set_turn(true);
    wait_for_turn(false);
}

static void host_starts(void)
{
    const video_probe_and_commit_control_t commit = {
        .bFrameIndex = 3, .dwFrameInterval = 333333, .dwMaxPayloadTransferSize = 1024,
    };
    assert(tud_video_commit_cb(0, 0, &commit) == VIDEO_ERROR_NONE);
    host_streams = true;
}

/* As TinyUSB at alternate setting 0: it forgets the frame that it sends. */
static void host_stops(void)
{
    host_streams = false;
    usb_frame = NULL;
}

static void frame_sent(void)
{
    usb_frame = NULL;
    tud_video_frame_xfer_complete_cb(0, 0);
}

static void test_memory_only_while_the_host_streams(void)
{
    assert(jetkvm_camera_prepare_usb() == ESP_OK);
    jetkvm_camera_usb_ready(true);
    run_task(5);
    assert(held == 0);

    for (int round = 0; round < 2; ++round) {
        host_starts();
        run_task(2);
        assert(held == 3 * JETKVM_CAMERA_FRAME_MAX_BYTES);
        assert(usb_frame && usb_frame_size > 0);
        host_stops();
        run_task(1);
        assert(held == 0);
    }
}

static void test_browser_frame_reaches_the_host(void)
{
    static uint8_t picture[JETKVM_CAMERA_FRAME_MAX_BYTES];
    const size_t size = jetkvm_camera_black_jpeg(picture, sizeof(picture), 640, 360);
    picture[size - 3] ^= 1;
    host_starts();
    jetkvm_camera_set_source(true);
    run_task(1);
    frame_sent();

    jetkvm_camera_push_chunk(picture, 100, false);
    jetkvm_camera_push_chunk(picture + 100, size - 100, true);
    run_task(1);
    assert(usb_frame && usb_frame_size == size);
    assert(memcmp(usb_frame, picture, size) == 0);

    /* A stream that stops frees the pieces of a frame that is not complete. */
    jetkvm_camera_push_chunk(picture, 100, false);
    host_stops();
    run_task(1);
    jetkvm_camera_push_chunk(picture, 100, false);
    host_starts();
    run_task(1);
    jetkvm_camera_stats_t before, after;
    jetkvm_camera_get_stats(&before);
    jetkvm_camera_push_chunk(picture + 100, size - 100, true);
    jetkvm_camera_get_stats(&after);
    assert(after.rejected == before.rejected + 1);
    host_stops();
    run_task(1);
}

static void test_refused_memory_is_asked_for_each_second(void)
{
    policy_refuses = true;
    refusals = 0;
    host_starts();
    run_task(350);
    assert(refusals == 4);
    assert(held == 0 && !usb_frame);
    policy_refuses = false;
    run_task(100);
    assert(held == 3 * JETKVM_CAMERA_FRAME_MAX_BYTES && usb_frame);
}

/* USB goes away while the host streams: TinyUSB can read the frame until it
 * is uninstalled. */
static void test_uninstall_frees_the_memory(void)
{
    jetkvm_camera_usb_ready(false);
    run_task(3);
    assert(held == 3 * JETKVM_CAMERA_FRAME_MAX_BYTES);
    host_stops();
    jetkvm_camera_usb_stopped();
    assert(held == 0);
}

int main(void)
{
    pthread_t task;
    assert(pthread_create(&task, NULL, run_camera_task, NULL) == 0);
    test_memory_only_while_the_host_streams();
    test_browser_frame_reaches_the_host();
    test_refused_memory_is_asked_for_each_second();
    test_uninstall_frees_the_memory();
    puts("jetkvm_camera frame memory: PASS");
    return 0;
}
