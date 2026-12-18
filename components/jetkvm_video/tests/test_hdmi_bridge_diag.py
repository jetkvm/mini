#!/usr/bin/env python3
"""Run the bridge fault record against a chip that stays silent, answers again
after a time with its setup or its reset values, or holds each probe for an
I2C timeout, and read the lines of the video debugging information."""

from pathlib import Path
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]

checks = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hdmi_bridge_diag.h"

#define MS(n) ((int64_t)(n) * 1000)

/* The chip: it answers from answers_from_us; each failed probe takes
 * fail_cost_us, as an I2C timeout does. */
static int64_t now_us;
static int64_t answers_from_us;
static int64_t fail_cost_us;
static bool kept;
static int probes;

static bool probe(void *arg, uint16_t *chipid, uint16_t *fifoctl,
                  bool *setup_kept)
{
    (void)arg;
    probes++;
    if (now_us < answers_from_us) {
        now_us += fail_cost_us;
        return false;
    }
    *chipid = 0x0000;
    *fifoctl = kept ? 0x0176 : 0x0010;
    *setup_kept = kept;
    return true;
}

static int64_t now(void *arg)
{
    (void)arg;
    return now_us;
}

static void sleep_ms(void *arg, uint32_t ms)
{
    (void)arg;
    now_us += MS(ms);
}

static hdmi_bridge_diag_window_t observe(int64_t fault_us, int64_t answers_from,
                                         int64_t fail_cost, bool setup_kept)
{
    now_us = fault_us;
    answers_from_us = answers_from;
    fail_cost_us = fail_cost;
    kept = setup_kept;
    probes = 0;
    return hdmi_bridge_diag_observe(fault_us, probe, now, sleep_ms, NULL);
}

static hdmi_bridge_diag_t diag;

static void fault(int64_t at_us, const char *reason, bool video)
{
    const hdmi_bridge_diag_sample_t sample = {
        .video = video, .sda = 1, .scl = 1, .resetn = 1,
        .temp_valid = true, .temp_decicelsius = 523,
    };
    hdmi_bridge_diag_fault(&diag, at_us, reason, "ESP_ERR_INVALID_RESPONSE",
                           &sample);
}

static void expect(const char *expected, int64_t at_us)
{
    char text[4096];
    const int written = hdmi_bridge_diag_format(text, sizeof(text), &diag,
                                                at_us);
    assert(written == (int)strlen(text));
    if (strcmp(text, expected) != 0) {
        fprintf(stderr, "got:\n%s\nexpected:\n%s\n", text, expected);
        assert(false);
    }
}

int main(void)
{
    /* A silent chip: probes 100 ms apart until 3 s after the fault, and
     * none after. */
    hdmi_bridge_diag_window_t window = observe(MS(1000), INT64_MAX, 0, false);
    assert(window.state == HDMI_BRIDGE_DIAG_WINDOW_SILENT);
    assert(window.failed_probes == 31 && probes == 31);
    assert(now_us == MS(4000));

    /* Each probe held for a 1 s I2C timeout: the window still ends after
     * 3 s. */
    window = observe(0, INT64_MAX, MS(1000), false);
    assert(window.state == HDMI_BRIDGE_DIAG_WINDOW_SILENT);
    assert(window.failed_probes == 3 && now_us == MS(3200));

    /* Answers from 420 ms with its reset values: the probe at 500 ms finds
     * it, after 5 failed probes. */
    window = observe(MS(1000), MS(1420), 0, false);
    assert(window.state == HDMI_BRIDGE_DIAG_WINDOW_ANSWERED);
    assert(window.answer_ms == 500 && window.failed_probes == 5);
    assert(!window.setup_kept && window.fifoctl == 0x0010);

    /* Answers at once with its setup: one probe. */
    window = observe(MS(1000), 0, 0, true);
    assert(window.state == HDMI_BRIDGE_DIAG_WINDOW_ANSWERED);
    assert(window.answer_ms == 0 && window.failed_probes == 0 && probes == 1);
    assert(window.setup_kept);

    expect("\nhdmi-bridge-diag: temp-c=none faults=0 shown=0 at-once-kept=0 "
           "at-once-lost=0 later-kept=0 later-lost=0 silent=0\n"
           "hdmi-bridge-polls: video=0 video-failed=0 idle=0 idle-failed=0",
           0);

    /* Polls count apart with and without video. */
    hdmi_bridge_diag_poll(&diag, true, true);
    hdmi_bridge_diag_poll(&diag, true, false);
    hdmi_bridge_diag_poll(&diag, false, true);
    diag.temp_valid = true;
    diag.temp_decicelsius = 487;

    /* A fault during video, silent for the window, then two resets without
     * an answer, one that answered and failed its setup, and one that
     * worked. A reset after it does not count. */
    fault(MS(141000), "stream stop", true);
    expect("\nhdmi-bridge-diag: temp-c=48.7 faults=1 shown=1 at-once-kept=0 "
           "at-once-lost=0 later-kept=0 later-lost=0 silent=0\n"
           "hdmi-bridge-polls: video=2 video-failed=1 idle=1 idle-failed=0\n"
           "hdmi-bridge-fault-1: uptime-s=141 age-s=0 reason=\"stream stop\" "
           "error=ESP_ERR_INVALID_RESPONSE video=on temp-c=52.3 sda=1 scl=1 "
           "resetn=1 before-reset=pending after-reset=pending",
           MS(141000));
    assert(hdmi_bridge_diag_window_pending(&diag));
    window = observe(MS(141000), INT64_MAX, 0, false);
    hdmi_bridge_diag_window_done(&diag, &window);
    assert(!hdmi_bridge_diag_window_pending(&diag));
    hdmi_bridge_diag_window_done(&diag, &window);
    hdmi_bridge_diag_reset(&diag, HDMI_BRIDGE_DIAG_RESET_NO_ANSWER);
    hdmi_bridge_diag_reset(&diag, HDMI_BRIDGE_DIAG_RESET_NO_ANSWER);
    hdmi_bridge_diag_reset(&diag, HDMI_BRIDGE_DIAG_RESET_SETUP_FAILED);
    hdmi_bridge_diag_reset(&diag, HDMI_BRIDGE_DIAG_RESET_OK);
    hdmi_bridge_diag_reset(&diag, HDMI_BRIDGE_DIAG_RESET_NO_ANSWER);
    expect("\nhdmi-bridge-diag: temp-c=48.7 faults=1 shown=1 at-once-kept=0 "
           "at-once-lost=0 later-kept=0 later-lost=0 silent=1\n"
           "hdmi-bridge-polls: video=2 video-failed=1 idle=1 idle-failed=0\n"
           "hdmi-bridge-fault-1: uptime-s=141 age-s=9 reason=\"stream stop\" "
           "error=ESP_ERR_INVALID_RESPONSE video=on temp-c=52.3 sda=1 scl=1 "
           "resetn=1 before-reset=silent-3000ms after-reset=no-answer,"
           "no-answer,setup-failed,ok up-after-resets=4",
           MS(150000));

    /* A fault without video that answers after 500 ms with its reset
     * values, and eight resets that answer and fail their setup: six are
     * listed. */
    fault(MS(200000), "no answer", false);
    window = observe(MS(200000), MS(200420), 0, false);
    hdmi_bridge_diag_window_done(&diag, &window);
    for (int i = 0; i < 8; i++) {
        hdmi_bridge_diag_reset(&diag, HDMI_BRIDGE_DIAG_RESET_SETUP_FAILED);
    }
    expect("\nhdmi-bridge-diag: temp-c=48.7 faults=2 shown=2 at-once-kept=0 "
           "at-once-lost=0 later-kept=0 later-lost=1 silent=1\n"
           "hdmi-bridge-polls: video=2 video-failed=1 idle=1 idle-failed=0\n"
           "hdmi-bridge-fault-1: uptime-s=141 age-s=59 reason=\"stream stop\" "
           "error=ESP_ERR_INVALID_RESPONSE video=on temp-c=52.3 sda=1 scl=1 "
           "resetn=1 before-reset=silent-3000ms after-reset=no-answer,"
           "no-answer,setup-failed,ok up-after-resets=4\n"
           "hdmi-bridge-fault-2: uptime-s=200 age-s=0 reason=\"no answer\" "
           "error=ESP_ERR_INVALID_RESPONSE video=off temp-c=52.3 sda=1 scl=1 "
           "resetn=1 before-reset=answered-500ms chipid=0x0000 fifoctl=0x0010 "
           "setup=lost after-reset=setup-failed,setup-failed,setup-failed,"
           "setup-failed,setup-failed,setup-failed,+2 up-after-resets=no",
           MS(200500));

    /* Ten more faults that answer at once, with their setup: the text keeps
     * the newest eight, and the totals keep all. */
    for (int i = 0; i < 10; i++) {
        fault(MS(300000 + i * 1000), "HPD raise", true);
        window = observe(MS(300000 + i * 1000), 0, 0, true);
        hdmi_bridge_diag_window_done(&diag, &window);
        hdmi_bridge_diag_reset(&diag, HDMI_BRIDGE_DIAG_RESET_OK);
    }
    char text[4096];
    const int full = hdmi_bridge_diag_format(text, sizeof(text), &diag,
                                             MS(400000));
    assert(full > 0);
    assert(strstr(text, " faults=12 shown=8 at-once-kept=10 at-once-lost=0 "
                        "later-kept=0 later-lost=1 silent=1\n"));
    assert(!strstr(text, "hdmi-bridge-fault-4:"));
    assert(strstr(text, "\nhdmi-bridge-fault-5: uptime-s=302 "));
    assert(strstr(text, "\nhdmi-bridge-fault-12: uptime-s=309 age-s=91 "
                        "reason=\"HPD raise\" error=ESP_ERR_INVALID_RESPONSE "
                        "video=on temp-c=52.3 sda=1 scl=1 resetn=1 "
                        "before-reset=answered-0ms chipid=0x0000 "
                        "fifoctl=0x0176 setup=kept after-reset=ok "
                        "up-after-resets=1"));
    /* A buffer one byte short drops the oldest record, not part of one. */
    assert(hdmi_bridge_diag_format(text, (size_t)full + 1, &diag,
                                   MS(400000)) == full);
    const int short_by_one = hdmi_bridge_diag_format(text, (size_t)full,
                                                     &diag, MS(400000));
    assert(short_by_one > 0 && short_by_one < full);
    assert(strstr(text, " faults=12 shown=7 "));
    assert(!strstr(text, "hdmi-bridge-fault-5:"));
    assert(strstr(text, "\nhdmi-bridge-fault-6: "));
    assert(text[short_by_one - 1] == '1');

    /* Too small for the totals: refused, not cut. */
    assert(hdmi_bridge_diag_format(text, 40, &diag, MS(400000)) == -1);

    /* Eight faults at their longest, next to 1300 bytes of the other lines
     * in the 4 KiB of the debugging text: the newest seven are shown. */
    for (int i = 0; i < 8; i++) {
        fault(MS(900000000 + i * 1000), "the bridge has its reset values",
              true);
        window = observe(MS(900000000 + i * 1000), MS(900002999 + i * 1000),
                         0, false);
        hdmi_bridge_diag_window_done(&diag, &window);
        for (int j = 0; j < 40; j++) {
            hdmi_bridge_diag_reset(&diag, HDMI_BRIDGE_DIAG_RESET_SETUP_FAILED);
        }
    }
    const size_t left = 4096 - 1300;
    const int longest = hdmi_bridge_diag_format(text, left, &diag,
                                                MS(1900000000));
    assert(longest > 0 && (size_t)longest < left);
    assert(strstr(text, " faults=20 shown=7 "));
    assert(strstr(text, "\nhdmi-bridge-fault-20: uptime-s=900007 "
                        "age-s=999993 reason=\"the bridge has its reset "
                        "values\" "));
    assert(strstr(text, " before-reset=answered-3000ms "));
    assert(strstr(text, ",setup-failed,+34 up-after-resets=no"));

    puts("HDMI bridge diagnostics: observation window, classes, resets, "
         "polls, eight records: PASS");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="video-hdmi-bridge-diag-") as directory:
    path = Path(directory)
    (path / "test.c").write_text(checks)
    subprocess.run([
        "cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2",
        "-fsanitize=address,undefined",
        "-I", str(component), str(path / "test.c"), "-o", str(path / "test"),
    ], check=True)
    subprocess.run([str(path / "test")], check=True)
