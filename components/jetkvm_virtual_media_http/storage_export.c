/* SPDX-License-Identifier: MIT */

#include "storage_export.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_tls.h"
#include "http_upload_gate.h"
#include "jetkvm_access.h"
#include "jetkvm_memory_policy.h"
#include "jetkvm_ota.h"
#include "jetkvm_storage_download.h"
#include "jetkvm_virtual_media.h"
#include "lwip/sockets.h"

#define EXPORT_BUFFER_SIZE (16U * 1024U)

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool parse_query(const char *uri, char *filename, uint32_t *generation,
                        bool *has_generation)
{
    const char *q = strchr(uri, '?');
    if (!q || strncmp(++q, "filename=", 9) != 0) return false;
    q += 9;
    size_t length = 0;
    while (*q && *q != '&') {
        unsigned char c = *q++;
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            int high = hex_digit(*q++);
            if (high < 0) return false;
            int low = hex_digit(*q++);
            if (low < 0) return false;
            c = (high << 4) | low;
        }
        if (!c || length + 1 >= JETKVM_VIRTUAL_MEDIA_FILENAME_CAPACITY) return false;
        filename[length++] = c;
    }
    filename[length] = '\0';
    if (!length) return false;
    *has_generation = *q != '\0';
    if (!*has_generation) return true;
    if (strncmp(q, "&generation=", 12) != 0) return false;
    q += 12;
    if (!*q) return false;
    uint64_t value = 0;
    while (*q) {
        if (*q < '0' || *q > '9') return false;
        value = value * 10 + (*q++ - '0');
        if (value > UINT32_MAX) return false;
    }
    *generation = value;
    return true;
}

static bool authorized(httpd_req_t *request, uint32_t epoch)
{
    return !http_upload_gate_cancelled() && jetkvm_access_epoch_valid(epoch) &&
           jetkvm_access_admits_socket(httpd_req_to_sockfd(request));
}

typedef struct {
    httpd_req_t *request;
    uint32_t epoch;
} export_wait_t;

static bool wait_cancelled(void *ctx)
{
    const export_wait_t *wait = ctx;
    if (!authorized(wait->request, wait->epoch)) return true;
    char byte;
    int fd = httpd_req_to_sockfd(wait->request);
    int received = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    if (received < 0) return errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR;
    if (received == 0) return true;
    httpd_handle_t server = wait->request->handle;
    if (!httpd_sess_get_transport_ctx(server, fd)) return false;

    /* A TLS close_notify precedes the FIN. HTTPD's TLS receive override
     * ignores MSG_DONTWAIT, so make the socket nonblocking for a partial
     * record. This GET has no body and closes after its only response. */
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return true;
    received = httpd_socket_recv(server, fd, &byte, 1, 0);
    if (fcntl(fd, F_SETFL, flags) < 0) return true;
    return received <= 0 && received != ESP_TLS_ERR_SSL_WANT_READ &&
           received != ESP_TLS_ERR_SSL_WANT_WRITE && received != HTTPD_SOCK_ERR_TIMEOUT;
}

static bool send_all(httpd_req_t *request, uint32_t epoch, const char *data, size_t length)
{
    while (length) {
        if (!authorized(request, epoch)) return false;
        int sent = httpd_send(request, data, length);
        if (sent <= 0) return false;
        data += sent;
        length -= sent;
    }
    return true;
}

static void stream_image(httpd_req_t *request, uint32_t epoch, const char *filename,
                         uint64_t size, char *buffer)
{
    /* httpd_resp_send takes a signed, 32-bit length. A 64-bit Content-Length
     * lets the browser detect a card removal even after the first 4 GiB. */
    int count = snprintf(buffer, EXPORT_BUFFER_SIZE,
                         "HTTP/1.1 200 OK\r\nConnection: close\r\n"
                         "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                         "Cross-Origin-Resource-Policy: same-origin\r\n"
                         "Content-Length: %" PRIu64 "\r\n"
                         "Content-Type: application/octet-stream\r\n"
                         "Content-Disposition: attachment; filename*=UTF-8''", size);
    if (count < 0 || count + 3 * strlen(filename) + 4 > EXPORT_BUFFER_SIZE) return;
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)filename; *p; ++p) {
        buffer[count++] = '%';
        buffer[count++] = hex[*p >> 4];
        buffer[count++] = hex[*p & 15];
    }
    memcpy(buffer + count, "\r\n\r\n", 4);
    if (!send_all(request, epoch, buffer, count + 4)) return;
    while (size && authorized(request, epoch)) {
        const size_t chunk = size < EXPORT_BUFFER_SIZE ? (size_t)size : EXPORT_BUFFER_SIZE;
        if (jetkvm_virtual_media_export_read(buffer, chunk) != ESP_OK ||
            !send_all(request, epoch, buffer, chunk)) return;
        size -= chunk;
    }
}

static void refuse(httpd_req_t *request, const char *status, const char *message)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "text/plain");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_sendstr(request, message);
}

void storage_export_send(httpd_req_t *request, uint32_t epoch)
{
    char filename[JETKVM_VIRTUAL_MEDIA_FILENAME_CAPACITY];
    uint32_t generation = 0;
    bool has_generation;
    if (!authorized(request, epoch)) return;
    if (!parse_query(request->uri, filename, &generation, &has_generation)) {
        refuse(request, "400 Bad Request", "Invalid filename or card generation.");
        return;
    }
    if (!jetkvm_ota_storage_export_begin()) {
        refuse(request, "409 Conflict", "An update is in progress.");
        return;
    }
    if (!jetkvm_storage_download_reserve_export()) {
        jetkvm_ota_storage_export_end();
        refuse(request, "409 Conflict", "A storage transfer is in progress.");
        return;
    }
    uint64_t size;
    export_wait_t wait = {.request = request, .epoch = epoch};
    esp_err_t err = jetkvm_virtual_media_export_open(
        filename, has_generation ? &generation : NULL, &size, wait_cancelled, &wait);
    if (err == ESP_OK) {
        jetkvm_memory_policy_reservation_t reservation = {0};
        const jetkvm_memory_policy_request_t memory = {
            .internal_bytes = JETKVM_MEMORY_DOWNLOAD_LINK_RESERVE_BYTES,
            .dma_bytes = JETKVM_MEMORY_DOWNLOAD_LINK_RESERVE_BYTES,
            .psram_bytes = EXPORT_BUFFER_SIZE,
            .psram_largest_block = EXPORT_BUFFER_SIZE,
        };
        err = ESP_ERR_NO_MEM;
        if (jetkvm_memory_policy_reserve("storage_export", &memory, &reservation)) {
            char *buffer = heap_caps_aligned_alloc(128, EXPORT_BUFFER_SIZE,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (buffer && jetkvm_memory_policy_download_connected(&reservation)) {
                stream_image(request, epoch, filename, size, buffer);
                err = ESP_OK;
            }
            heap_caps_free(buffer);
            jetkvm_memory_policy_release(&reservation);
        }
        jetkvm_virtual_media_export_close();
    }
    jetkvm_storage_download_release_export();
    jetkvm_ota_storage_export_end();
    if (err == ESP_ERR_NOT_FINISHED || !authorized(request, epoch)) return;
    if (err == ESP_ERR_INVALID_ARG) {
        refuse(request, "400 Bad Request", "Select a complete image.");
    } else if (err == ESP_ERR_NOT_FOUND) {
        refuse(request, "404 Not Found", "Image not found.");
    } else if (err == ESP_ERR_INVALID_STATE) {
        refuse(request, "409 Conflict", "Storage is busy or the card has changed.");
    } else if (err != ESP_OK) {
        refuse(request, "503 Service Unavailable", "Image unavailable.");
    }
}
