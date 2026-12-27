#!/usr/bin/env python3
"""Run the production refresh worker of jetkvm_tls.c with a model of
set_state().

A new address makes the worker check the self-signed certificate's names.
A change that is being applied refuses it ("TLS service busy"). The worker
then tries again, once a second, so that the certificate does not keep the
old names. Another failure, and a stop of the TLS service, end it at once.
An address that comes while the worker runs makes it check the names once
more.
"""
from pathlib import Path
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]
source = (component / 'jetkvm_tls.c').read_text()
worker = source[source.index('#define REFRESH_TRIES'):source.index('static void refresh_names(void)\n{')]
harness = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define portMAX_DELAY 0
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_LOGW(tag, ...) ((void)(tag), warnings++)
static const char *TAG = "t";
static int warnings;
static void *s_mutex;
static bool s_stopping;
static int held;
static void xSemaphoreTake(void *mutex, int wait) { (void)mutex; (void)wait; assert(held++ == 0); }
static void xSemaphoreGive(void *mutex) { (void)mutex; assert(--held == 0); }
static const char REFRESH_NAMES = 0;
/* The answers of set_state(), one per call: NULL is success. */
static const char *answers[400];
static int calls, delays, deleted, address_at;
static atomic_int *refresh;
static bool set_state(const char *mode, const char *certificate, const char *key, char *error, size_t capacity, void *ctx)
{
    assert(!strcmp(mode, "self-signed") && !*certificate && !*key && ctx == &REFRESH_NAMES && held == 0);
    const char *answer = answers[calls++];
    if (calls == address_at) atomic_store(refresh, 2);
    if (answer) snprintf(error, capacity, "%s", answer);
    return answer == NULL;
}
static void vTaskDelay(int ms) { assert(ms == 1000); ++delays; }
static void vTaskDeleteWithCaps(void *task) { (void)task; deleted++; }
@WORKER@
static void run(void)
{
    calls = delays = deleted = warnings = 0;
    refresh = &s_refresh;
    atomic_store(&s_refresh, REFRESH_AGAIN);
    refresh_worker(NULL);
    assert(deleted == 1 && atomic_load(&s_refresh) == REFRESH_IDLE);
}
int main(void)
{
    static const char *const BUSY = "TLS service busy";
    _Static_assert(REFRESH_AGAIN == 2, "set_state() of this test uses the value");
    /* Names that are the Mini's: one call. */
    run();
    assert(calls == 1 && delays == 0 && warnings == 0);
    /* An apply in progress: again after a second, until it is done. */
    answers[0] = BUSY; answers[1] = BUSY; answers[2] = NULL;
    run();
    assert(calls == 3 && delays == 2 && warnings == 0);
    answers[0] = answers[1] = NULL;
    address_at = 1;
    run();
    assert(calls == 2 && delays == 0 && warnings == 0);
    address_at = 0;
    answers[0] = "Certificate generation failed"; answers[1] = NULL;
    run();
    assert(calls == 1 && delays == 0 && warnings == 1);
    answers[0] = "TLS memory unavailable";
    run();
    assert(calls == 1 && warnings == 1);
    /* A stop of the TLS service ends the worker. */
    answers[0] = BUSY; answers[1] = NULL;
    s_stopping = true;
    run();
    assert(calls == 1 && delays == 0 && warnings == 1);
    s_stopping = false;
    /* An apply that does not end: the worker ends after REFRESH_TRIES calls. */
    for (int i = 0; i < 400; i++) answers[i] = BUSY;
    run();
    assert(calls == REFRESH_TRIES && delays == REFRESH_TRIES - 1 && warnings == 1);
    puts("ok");
    return 0;
}
'''
harness = harness.replace('@WORKER@', worker)
with tempfile.TemporaryDirectory() as directory:
    c = Path(directory) / 'refresh.c'
    c.write_text(harness)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(c), '-o', str(Path(directory) / 'refresh')], check=True)
    subprocess.run([str(Path(directory) / 'refresh')], check=True, stdout=subprocess.DEVNULL)
print('TLS name refresh: tries again while a change is applied: PASS')
