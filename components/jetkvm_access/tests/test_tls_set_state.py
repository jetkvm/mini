#!/usr/bin/env python3
"""Run the production setTLSState handler of jetkvm_tls.c with models of its
certificate, storage and worker calls.

"self-signed" on a Mini that has its self-signed certificate must change
nothing: a new certificate closes the HTTPS sessions, the one of the page
that asks too, and ends the exception that a browser stored for the old
one. A certificate that does not name the Mini's host name and address any
more is made again, by that call and by the worker for a new address. The
worker changes nothing on a Mini without a self-signed certificate. Every
other change makes, stores and applies a new record.
"""
from pathlib import Path
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]
source = (component / 'jetkvm_tls.c').read_text()
get_state = source[source.index('static bool get_state('):source.index('static void apply_worker(')]
set_state = source[source.index('static bool set_state('):source.index('esp_err_t jetkvm_tls_init(')]
header = (component / 'include/jetkvm_tls.h').read_text()
record = header[header.index('#define JETKVM_TLS_CERT_MAX'):header.index('/* apply runs')]
harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TLS_MAGIC 0x314c544aU
#define portMAX_DELAY 0
#define pdPASS 1
#define MALLOC_CAP_RTCRAM 0
#define MALLOC_CAP_INTERNAL 0
#define MALLOC_CAP_8BIT 0
typedef void *TaskHandle_t;
RECORD
static void *s_mutex;
static jetkvm_tls_config_t *s_config, *s_previous;
static bool s_pending, s_stopping, s_applied;
static int held;
static void xSemaphoreTake(void *mutex, int wait) { (void)mutex; (void)wait; assert(held++ == 0); }
static void xSemaphoreGive(void *mutex) { (void)mutex; assert(--held == 0); }
static jetkvm_tls_config_t *allocate_config(void) { return calloc(1, sizeof(jetkvm_tls_config_t)); }
static void destroy(jetkvm_tls_config_t *config) { free(config); }
static unsigned made, saved, workers, notified;
static bool time_ok = true;
/* Each certificate that the Mini makes is a new one. */
static bool self_signed(jetkvm_tls_config_t *config)
{
    if (!time_ok) return false;
    snprintf(config->certificate, sizeof(config->certificate), "certificate %u", ++made);
    strcpy(config->private_key, "key");
    return true;
}
static bool valid_pair(const jetkvm_tls_config_t *config) { return !strcmp(config->private_key, "key of the certificate"); }
/* Whether the certificate in use names the Mini's host name and address. */
static bool names_ok = true;
static bool names_current(const jetkvm_tls_config_t *config) { assert(config == s_config); return names_ok; }
/* The worker for a new address passes this as ctx. */
static const char REFRESH_NAMES = 0;
static bool save(const jetkvm_tls_config_t *config) { (void)config; saved++; return true; }
static void apply_worker(void *argument) { (void)argument; }
static int xTaskCreateWithCaps(void (*task)(void *), const char *name, int stack, void *argument, int priority,
                               TaskHandle_t *handle, int caps)
{
    (void)task; (void)name; (void)stack; (void)argument; (void)priority; (void)caps;
    workers++;
    *handle = (void *)1;
    return pdPASS;
}
static void vTaskDeleteWithCaps(TaskHandle_t handle) { (void)handle; workers--; }
static void xTaskNotifyGive(TaskHandle_t handle) { (void)handle; notified++; }
SET_STATE
static char error[64];
static bool by_hand(const char *mode, const char *certificate, const char *key)
{
    return set_state(mode, certificate, key, error, sizeof(error), NULL);
}
static bool by_worker(void)
{
    return set_state("self-signed", "", "", error, sizeof(error), (void *)&REFRESH_NAMES);
}
/* The apply worker has applied the record. */
static void applied(void)
{
    free(s_previous);
    s_previous = NULL;
    s_applied = true;
    s_pending = false;
}
int main(void)
{
    s_config = allocate_config();
    strcpy(s_config->mode, "disabled");

    /* The worker for a new address changes nothing on a Mini with HTTPS off. */
    const jetkvm_tls_config_t *in_use = s_config;
    names_ok = false;
    assert(by_worker() && s_config == in_use && !strcmp(s_config->mode, "disabled") && made == 0 && saved == 0 && !s_pending);
    names_ok = true;

    s_applied = true;
    char mode[16], certificate[64];
    bool ready = true;
    /* The first "self-signed" makes, stores and applies a certificate. */
    assert(by_hand("self-signed", "", ""));
    assert(made == 1 && saved == 1 && notified == 1 && s_pending && !strcmp(s_config->certificate, "certificate 1"));
    assert(get_state(mode, sizeof(mode), certificate, sizeof(certificate), &ready, NULL));
    assert(!strcmp(mode, "self-signed") && !ready);
    /* A second call while the first is applied is refused. */
    assert(!by_hand("self-signed", "", "") && !strcmp(error, "TLS service busy"));
    applied();
    assert(get_state(mode, sizeof(mode), certificate, sizeof(certificate), &ready, NULL));
    assert(!strcmp(mode, "self-signed") && ready);

    /* "self-signed" again, by hand or by the worker: the same record, no new
     * certificate, nothing stored, no worker. */
    in_use = s_config;
    assert(by_hand("self-signed", "", "") && by_worker());
    assert(s_config == in_use && made == 1 && saved == 1 && notified == 1 && workers == 1 && !s_pending && !s_previous);
    assert(!strcmp(s_config->certificate, "certificate 1") && held == 0);

    /* The port does not have the certificate (the Mini could not open it at
     * its start): "self-signed" is a change, and the worker for a new
     * address tries again too. */
    s_applied = false;
    assert(by_hand("self-signed", "", "") && made == 2 && saved == 2 && s_pending);
    applied();
    s_applied = false;
    assert(by_worker() && made == 3 && saved == 3 && s_pending);
    applied();
    made = saved = 1;
    snprintf(s_config->certificate, sizeof(s_config->certificate), "certificate 1");

    /* The Mini has another address: the worker makes the certificate again,
     * and so does "self-signed" by hand. */
    names_ok = false;
    assert(by_worker() && made == 2 && saved == 2 && s_pending && !strcmp(s_config->certificate, "certificate 2"));
    applied();
    assert(by_hand("self-signed", "", "") && made == 3 && saved == 3);
    applied();
    names_ok = true;

    /* "disabled" and then "self-signed" makes a new certificate. */
    assert(by_hand("disabled", "", "") && saved == 4 && !s_config->certificate[0]);
    applied();
    assert(by_hand("self-signed", "", "") && made == 4 && saved == 5 && !strcmp(s_config->certificate, "certificate 4"));
    applied();

    /* A custom pair takes the place of the self-signed one, and of a custom one. */
    assert(by_hand("custom", "first", "key of the certificate") && saved == 6);
    applied();
    assert(by_hand("custom", "second", "key of the certificate") && saved == 7 && !strcmp(s_config->certificate, "second"));
    applied();
    /* The worker leaves a custom pair, whatever it names. */
    names_ok = false;
    in_use = s_config;
    assert(by_worker() && s_config == in_use && !strcmp(s_config->mode, "custom") && made == 4 && saved == 7 && !s_pending);
    names_ok = true;
    /* From a custom pair, "self-signed" makes a certificate. */
    assert(by_hand("self-signed", "", "") && made == 5 && saved == 8);
    applied();

    /* What cannot be used changes nothing. */
    in_use = s_config;
    assert(!by_hand("custom", "third", "another key") && s_config == in_use && saved == 8);
    assert(!by_hand("enabled", "", "") && !strcmp(error, "Invalid TLS mode"));
    assert(by_hand("disabled", "", ""));
    applied();
    time_ok = false;
    assert(!by_hand("self-signed", "", "") && !strcmp(s_config->mode, "disabled") && !s_pending);
    assert(held == 0);
    free(s_config);
    puts("TLS setting: a mode in use stays, new names and every change make and store a new record: OK");
    return 0;
}
'''.replace('RECORD', record).replace('SET_STATE', get_state + set_state)
with tempfile.TemporaryDirectory() as directory:
    c = Path(directory) / 'set_state.c'
    binary = Path(directory) / 'set_state'
    c.write_text(harness)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', str(c), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
