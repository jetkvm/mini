#!/usr/bin/env python3
"""Run the production refresh worker of jetkvm_tls.c with a model of
set_state().

A new address makes the worker check the self-signed certificate's names.
A change that is being applied refuses it ("TLS service busy"), and at boot
the address can come before the clock is set, when no certificate can be
dated. In both cases the worker tries again, once a second, so that the
certificate does not keep the old names. Another failure, and a stop of the
TLS service, end it at once.
"""
from pathlib import Path
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]
source = (component / 'jetkvm_tls.c').read_text()
clock = source[source.index('#define CLOCK_SET'):source.index('\n', source.index('#define CLOCK_SET'))]
worker = source[source.index('#define REFRESH_TRIES'):source.index('static void refresh_names(void)\n{')]
harness = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define portMAX_DELAY 0
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_LOGW(tag, ...) ((void)(tag), warnings++)
@CLOCK@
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
static int calls, delays, deleted, clock_set_in_call = -1;
static time_t now;
static time_t mock_time(time_t *t) { (void)t; return now; }
#define time mock_time
static bool set_state(const char *mode, const char *certificate, const char *key, char *error, size_t capacity, void *ctx)
{
    assert(!strcmp(mode, "self-signed") && !*certificate && !*key && ctx == &REFRESH_NAMES && held == 0);
    if (calls == clock_set_in_call) now = CLOCK_SET + 1;
    const char *answer = answers[calls++];
    if (answer) snprintf(error, capacity, "%s", answer);
    return answer == NULL;
}
/* A clock that is not set yet is set at the third second. */
static void vTaskDelay(int ms) { assert(ms == 1000); if (++delays == 3) now = CLOCK_SET + 1; }
static void vTaskDeleteWithCaps(void *task) { (void)task; deleted++; }
static atomic_bool s_refreshing;
@WORKER@
static void run(time_t at)
{
    calls = delays = deleted = warnings = 0;
    now = at;
    atomic_store(&s_refreshing, true);
    refresh_worker(NULL);
    assert(deleted == 1 && !atomic_load(&s_refreshing));
}
int main(void)
{
    static const char *const BUSY = "TLS service busy";
    static const char *const UNDATED = "Certificate generation failed; check device time";
    /* Names that are the Mini's: one call. */
    run(CLOCK_SET + 1);
    assert(calls == 1 && delays == 0 && warnings == 0);
    /* An apply in progress: again after a second, until it is done. */
    answers[0] = BUSY; answers[1] = BUSY; answers[2] = NULL;
    run(CLOCK_SET + 1);
    assert(calls == 3 && delays == 2 && warnings == 0);
    /* Before the clock is set: again until it is, then the certificate. */
    answers[0] = UNDATED; answers[1] = UNDATED; answers[2] = UNDATED; answers[3] = NULL;
    run(0);
    assert(calls == 4 && delays == 3 && warnings == 0);
    /* The clock is set during a try that failed for want of it: one more. */
    answers[0] = UNDATED; answers[1] = NULL;
    clock_set_in_call = 0;
    run(0);
    assert(calls == 2 && delays == 1 && warnings == 0);
    clock_set_in_call = -1;
    /* A failure with the clock set is not tried again. */
    answers[0] = UNDATED; answers[1] = NULL;
    run(CLOCK_SET + 1);
    assert(calls == 1 && delays == 0 && warnings == 1);
    answers[0] = "TLS memory unavailable";
    run(CLOCK_SET + 1);
    assert(calls == 1 && warnings == 1);
    /* A stop of the TLS service ends the worker. */
    answers[0] = BUSY; answers[1] = NULL;
    s_stopping = true;
    run(CLOCK_SET + 1);
    assert(calls == 1 && delays == 0 && warnings == 1);
    s_stopping = false;
    /* An apply that does not end: the worker ends after REFRESH_TRIES calls. */
    for (int i = 0; i < 400; i++) answers[i] = BUSY;
    run(CLOCK_SET + 1);
    assert(calls == REFRESH_TRIES && delays == REFRESH_TRIES - 1 && warnings == 1);
    puts("ok");
    return 0;
}
'''
harness = harness.replace('@CLOCK@', clock).replace('@WORKER@', worker)
with tempfile.TemporaryDirectory() as directory:
    c = Path(directory) / 'refresh.c'
    c.write_text(harness)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(c), '-o', str(Path(directory) / 'refresh')], check=True)
    subprocess.run([str(Path(directory) / 'refresh')], check=True, stdout=subprocess.DEVNULL)
print('TLS name refresh: tries again while a change is applied and until the clock is set: PASS')
