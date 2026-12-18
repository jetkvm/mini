/* SPDX-License-Identifier: MIT */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "upload_identity_contract.h"

typedef int esp_err_t, TaskHandle_t;
typedef unsigned UINT;
enum { ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_ARG, ESP_ERR_NOT_FOUND,
       ESP_ERR_INVALID_SIZE, ESP_ERR_NO_MEM, ESP_ERR_NOT_FINISHED, AM_DIR = 16, FA_READ, FA_OPEN_EXISTING };
#define JETKVM_VIRTUAL_MEDIA_UPLOAD_TOKEN_INVALID 0
static _Atomic uint32_t s_format_epoch;
#define IMAGES_FOLDER "/jetkvm/images"
#define JETKVM_VIRTUAL_MEDIA_FILENAME_CAPACITY 256U
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) (ms)
#define xSemaphoreTake(lock, timeout) take(lock, timeout)
#define xSemaphoreGive(lock) (*(lock) = 0)
#define xTaskNotifyGive(task) ((void)(task))
#define esp_timer_get_time() 10
#define jetkvm_time_sync_ready() true
#define jetkvm_ota_session_active() false
static struct {
    int *lock, task, next_auto_update_us;
    bool stopping, side_active, storage_export;
    struct { bool auto_update_enabled; } config;
    struct { bool updating; } state;
    struct { bool pending, include_prerelease, manual, reset_config;
             char app_constraint[32], system_constraint[32]; } request;
} s_ota;
static struct {
    int *mutex;
    struct { char *buf; } image;
    uint32_t card_generation;
    bool filesystem_mounted, image_open, exporting, upload_open, upload_claim_pending;
    unsigned upload_owner_token;
    void *upload_staging;
} s_ctx;

typedef struct { int fattrib; uint64_t fsize; char fname[256]; } FILINFO;
static FILINFO file;
static bool fail_close;
static bool present, busy, revoked, cancel, disconnected, short_read, no_memory;
static unsigned leases;
static uint64_t read_count, sent_count;
static unsigned contention;
static bool format_while_waiting;
static bool incoming;
static int take(int *lock, unsigned timeout)
{
    if (lock == s_ctx.mutex && timeout && contention) {
        if (format_while_waiting) s_format_epoch += 2;
        --contention;
        return 0;
    }
    assert(!*lock);
    return *lock = 1;
}
static int peek(void)
{
    errno = EAGAIN;
    return incoming ? 1 : disconnected ? 0 : -1;
}
#define recv(fd, byte, len, flags) ((void)(fd), (void)(byte), peek())
static char header[1024];
static size_t used;
static int result_status;

#define lock_context() (xSemaphoreTake(s_ctx.mutex, 0) ? ESP_OK : ESP_ERR_INVALID_STATE)
#define unlock_context() xSemaphoreGive(s_ctx.mutex)
#define card_detected() present
#define make_image_path(name, path, length) (strcpy(path, name), ESP_OK)
#define fat_result(result) (result)
#define f_stat(path, info) (*(info) = file, ESP_OK)
#define FF_FS_TINY 0
#define FF_USE_DYN_BUFFER 1
#define ff_memfree free
#define f_open(fp, path, mode) (assert(!(fp)->buf), (fp)->buf = malloc(512), ESP_OK)
#define f_close(fp) (fail_close ? -1 : (free((fp)->buf), (fp)->buf = NULL, ESP_OK))
static int f_read(void *image, void *data, size_t length, UINT *got)
{
    assert(image == &s_ctx.image && s_ctx.image.buf && *s_ctx.mutex && length <= 16384);
    *got = short_read ? length - 1 : length;
    ((char *)data)[0] = 'a';
    read_count += *got;
    return ESP_OK;
}

typedef void *httpd_handle_t;
typedef struct { const char *uri; httpd_handle_t handle; } httpd_req_t;
enum { ESP_TLS_ERR_SSL_WANT_READ = -10, ESP_TLS_ERR_SSL_WANT_WRITE = -11,
       HTTPD_SOCK_ERR_TIMEOUT = -3 };
static bool tls_alert, partial_record;
static int socket_flags;
static int set_flags(int fd, int cmd, int flags)
{
    assert(fd == 1);
    if (cmd == F_GETFL) return socket_flags;
    assert(cmd == F_SETFL);
    socket_flags = flags;
    return 0;
}
static int read_record(void)
{
    assert(socket_flags & O_NONBLOCK);
    if (partial_record) {
        partial_record = false;
        return ESP_TLS_ERR_SSL_WANT_READ;
    }
    return 0;
}
#define fcntl set_flags
#define httpd_sess_get_transport_ctx(server, fd) ((server) && tls_alert)
#define httpd_socket_recv(server, fd, data, size, flags) read_record()
typedef int jetkvm_memory_policy_reservation_t;
typedef struct { size_t internal_bytes, dma_bytes, psram_bytes, psram_largest_block; }
    jetkvm_memory_policy_request_t;
#define JETKVM_MEMORY_DOWNLOAD_LINK_RESERVE_BYTES 4096
#define jetkvm_memory_policy_reserve(name, request, ticket) \
    ((void)(request), (void)(ticket), ++leases, true)
#define jetkvm_memory_policy_download_connected(ticket) (leases == 1)
#define jetkvm_memory_policy_release(ticket) (--leases)
#define heap_caps_aligned_alloc(alignment, size, caps) (no_memory ? NULL : malloc(size))
#define heap_caps_free free
#define jetkvm_storage_download_reserve_export() (!busy && (busy = true))
#define jetkvm_storage_download_release_export() (busy = false)
#define http_upload_gate_cancelled() cancel
#define jetkvm_access_epoch_valid(epoch) ((epoch) == 1 && !revoked)
#define jetkvm_access_admits_socket(fd) ((fd) >= 0)
#define httpd_req_to_sockfd(request) ((request) ? 1 : -1)
#define httpd_resp_set_status(request, text) (result_status = atoi(text))
#define httpd_resp_set_type(request, type) ((void)(request))
#define httpd_resp_set_hdr(request, key, value) ((void)0)
#define httpd_resp_sendstr(request, message) ((void)(message))

static bool auto_update_due(void);
esp_err_t jetkvm_ota_try_update(const char *, const char *, bool, bool);
enum { NORMAL, REVOKE, REMOVE, CANCEL } action;
static int httpd_send(httpd_req_t *request, const char *data, size_t length)
{
    assert(request && !*s_ctx.mutex && !*s_ota.lock);
    assert(busy && s_ctx.exporting && !auto_update_due());
    assert(jetkvm_ota_try_update(NULL, NULL, false, false) == ESP_ERR_INVALID_STATE);
    if (!read_count) {
        size_t n = length < 9 ? length : 9;
        assert(used + n < sizeof(header));
        memcpy(header + used, data, n);
        used += n;
        header[used] = 0;
        return n;
    }
    if (disconnected) return -1;
    if (action == REVOKE) revoked = true;
    if (action == REMOVE) present = false;
    if (action == CANCEL) cancel = true;
    size_t n = length > 1024 ? length - 37 : length;
    sent_count += n;
    return n;
}

#include "production.inc"

static void get(const char *uri, int expected)
{
    read_count = sent_count = used = result_status = 0;
    header[0] = 0;
    storage_export_send(&(httpd_req_t){uri, &result_status}, 1);
    assert(expected == result_status && !leases && !s_ctx.exporting && !s_ota.storage_export);
    assert(!*s_ota.lock && !*s_ctx.mutex && !s_ctx.image.buf);
    if (expected) assert(!used && !read_count);
}

int main(void)
{
    int card_lock = 0, ota_lock = 0;
    s_ota.lock = &ota_lock;
    s_ota.config.auto_update_enabled = true;
    s_ctx.mutex = &card_lock;
    s_ctx.filesystem_mounted = present = true;
    s_ctx.card_generation = 7;
    strcpy(file.fname, "a +%.img");
    file.fsize = (1ULL << 32) + 99;
    const char *url = "?filename=a+%2b%25.img&generation=7";
    get(url, 0);
    assert(sent_count == file.fsize && read_count == sent_count);
    assert(strstr(header, "Content-Length: 4294967395\r\n"));
    assert(strstr(header, "attachment; filename*=UTF-8''%61%20%2B%25%2E%69%6D%67\r\n\r\n"));
    const char *invalid[] = {
        "", "?filename=", "?filename=a%", "?filename=a%1", "?filename=a%0G",
        "?filename=a%00", "?filename=%2e%2e%2fother", "?filename=bad%0d%0a",
        "?filename=a.INCOMPLETE", "?filename=a.incomplete.identity.tmp",
        "?filename=a.incomplete.identity", "?filename=a.incomplete.",
        "?filename=a&filename=b", "?filename=b&generation=4294967296",
    };
    for (size_t i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i) get(invalid[i], 400);
    get("?filename=PART~1.INC", 404);
    get("?filename=a+%2B%25.img&generation=6", 409);
    s_format_epoch = 1;
    get(url, 409);
    s_format_epoch = 2;
    contention = 3;
    format_while_waiting = true;
    get(url, 409);
    assert(contention == 2);
    format_while_waiting = false;
    disconnected = true;
    get(url, 0);
    assert(!used && !read_count && contention == 1);
    disconnected = false;
    contention = 4;
    incoming = tls_alert = partial_record = true;
    get(url, 0);
    assert(!used && !read_count && contention == 2 && !socket_flags);
    incoming = tls_alert = false;
    s_ctx.upload_open = true;
    s_ctx.upload_owner_token = 1;
    get(url, 409);
    s_ctx.upload_owner_token = 0;
    contention = 4;
    file.fsize = 65537;
    get(url, 0);
    assert(sent_count == file.fsize && !contention && s_ctx.upload_open);
    bool *blocked[] = { &s_ctx.upload_claim_pending, &s_ctx.image_open, &s_ota.request.pending,
                        &s_ota.state.updating, &s_ota.side_active, &busy };
    for (size_t i = 0; i < sizeof(blocked)/sizeof(*blocked); ++i) {
        *blocked[i] = true;
        get(url, 409);
        assert(*blocked[i]);
        *blocked[i] = false;
    }
    present = false;
    get(url, 409);
    present = no_memory = true;
    get(url, 503);
    no_memory = false;
    short_read = fail_close = true;
    get(url, 0);
    assert(used && !sent_count);
    short_read = fail_close = false;
    disconnected = true;
    get(url, 0);
    assert(read_count && !sent_count);
    disconnected = false;
    for (action = REVOKE; action <= CANCEL; ++action) {
        get(url, 0);
        assert(read_count == EXPORT_BUFFER_SIZE && sent_count < file.fsize);
        present = true;
        revoked = cancel = false;
    }
    assert(!busy && !s_ctx.image.buf && auto_update_due());
    assert(jetkvm_ota_try_update(NULL, NULL, false, false) == ESP_OK);
    get(url, 409);
    puts("TF image export: PASS");
}
