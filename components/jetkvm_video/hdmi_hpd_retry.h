/* When the capture task pulses HPD, resets the receiver's PHY or sets the
 * bridge up again because the source sends no video after the Mini raised
 * HPD. Some sources do not start their output after a hot plug: a Mac's
 * DP-to-HDMI converter can stay off with +5 V on the cable and the Mini
 * listed as a display, until it sees another hot plug.
 *
 * The retry is armed by each HPD rise of the Mini (boot, EDID write, host
 * display shown again) and disarmed by the first detected signal after it.
 * A source that sent video once and then stops (display sleep, host off)
 * gets no pulse: an HPD pulse turns a sleeping Linux output on again.
 * After HDMI_HPD_RETRY_MAX_PULSES pulses without a signal, the retry resets
 * the receiver's PHY, then sets the bridge up as at boot, and then repeats
 * both at a calm interval. The steps do not arm the retry again.
 *
 * No clock of its own: the caller gives the time. Capture task only. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Wait without a signal before each pulse, counted from the HPD rise
 * before it. A working source sends video within a few seconds of the rise.
 * The waits grow, so a host that stays without output, such as one asleep
 * when the Mini restarts, sees one hot plug a minute at most. */
#define HDMI_HPD_RETRY_FIRST_US  (INT64_C(10) * 1000 * 1000)
#define HDMI_HPD_RETRY_SECOND_US (INT64_C(30) * 1000 * 1000)
#define HDMI_HPD_RETRY_LATER_US  (INT64_C(60) * 1000 * 1000)
/* Pulses after one HPD rise of the Mini. A source that stays without video
 * after these gets the steps below. */
#define HDMI_HPD_RETRY_MAX_PULSES 5
/* Wait from a PHY reset to the bridge setup after it. A bridge setup holds
 * HPD low for TC_HPD_LOW_MIN_MS, so the source sees a hot plug: the wait
 * from a bridge setup to the next PHY reset is long. */
#define HDMI_HPD_RETRY_STEP_US   (INT64_C(60) * 1000 * 1000)
#define HDMI_HPD_RETRY_REPEAT_US (INT64_C(600) * 1000 * 1000)

typedef enum {
    HDMI_HPD_RETRY_IDLE,
    /* The caller must pulse HPD now. */
    HDMI_HPD_RETRY_PULSE,
    /* The caller must reset the receiver's PHY now. */
    HDMI_HPD_RETRY_PHY_RESET,
    /* The caller must reset the bridge and set it up as at boot now. */
    HDMI_HPD_RETRY_BRIDGE_SETUP,
    /* Never returned by hdmi_hpd_retry_due(): a setup that a user asked for,
     * which arms the retry with hdmi_hpd_retry_arm_after(). */
    HDMI_HPD_RETRY_MANUAL_SETUP,
} hdmi_hpd_retry_action_t;

typedef struct {
    /* No signal detected since the Mini's last HPD rise. */
    bool armed;
    /* The wait for the next action runs since wait_start_us. */
    bool waiting;
    int64_t wait_start_us;
    /* Pulses since the last arm. */
    uint32_t pulses;
    /* Pulses since the last arm or since +5 V returned; picks the wait. */
    uint32_t pulses_since_5v;
    /* PHY resets and bridge setups since the last arm, in turn. */
    uint32_t steps;
    /* The last action since the last arm; IDLE for none. */
    hdmi_hpd_retry_action_t last;
} hdmi_hpd_retry_t;

static inline int64_t hdmi_hpd_retry_wait_us(const hdmi_hpd_retry_t *retry)
{
    if (retry->steps > 0) {
        return retry->steps % 2 ? HDMI_HPD_RETRY_STEP_US :
                                  HDMI_HPD_RETRY_REPEAT_US;
    }
    return retry->pulses_since_5v == 0 ? HDMI_HPD_RETRY_FIRST_US :
           retry->pulses_since_5v == 1 ? HDMI_HPD_RETRY_SECOND_US :
                                         HDMI_HPD_RETRY_LATER_US;
}

/* The Mini raised HPD, or holds it low and raises it later. */
static inline void hdmi_hpd_retry_arm(hdmi_hpd_retry_t *retry)
{
    *retry = (hdmi_hpd_retry_t) {.armed = true};
}

/* The Mini raised HPD with an action of its own, which a signal after it
 * reports. */
static inline void hdmi_hpd_retry_arm_after(hdmi_hpd_retry_t *retry,
                                            hdmi_hpd_retry_action_t action)
{
    *retry = (hdmi_hpd_retry_t) {.armed = true, .last = action};
}

/* The receiver detected a signal. Returns the last action since the arm
 * when the retry was armed, else IDLE. */
static inline hdmi_hpd_retry_action_t
hdmi_hpd_retry_signal(hdmi_hpd_retry_t *retry)
{
    const hdmi_hpd_retry_action_t last =
        retry->armed ? retry->last : HDMI_HPD_RETRY_IDLE;
    *retry = (hdmi_hpd_retry_t) {0};
    return last;
}

/* One pass of the capture loop with HPD high and no detected signal.
 * Returns the action the caller must take now; the next wait then starts
 * at the first such pass after HPD is high again. Without +5 V the wait
 * starts over; before the steps, it starts with the first interval, and the
 * pulses already sent still count. While held (an OTA install), a step that
 * is due waits; pulses do not. */
static inline hdmi_hpd_retry_action_t
hdmi_hpd_retry_due(hdmi_hpd_retry_t *retry, int64_t now_us, bool cable_5v,
                   bool held)
{
    if (!retry->armed) {
        return HDMI_HPD_RETRY_IDLE;
    }
    if (!cable_5v) {
        retry->waiting = false;
        retry->pulses_since_5v = 0;
        return HDMI_HPD_RETRY_IDLE;
    }
    if (!retry->waiting) {
        retry->waiting = true;
        retry->wait_start_us = now_us;
        return HDMI_HPD_RETRY_IDLE;
    }
    if (now_us - retry->wait_start_us < hdmi_hpd_retry_wait_us(retry)) {
        return HDMI_HPD_RETRY_IDLE;
    }
    if (retry->pulses < HDMI_HPD_RETRY_MAX_PULSES) {
        retry->waiting = false;
        retry->pulses++;
        retry->pulses_since_5v++;
        retry->last = HDMI_HPD_RETRY_PULSE;
        return HDMI_HPD_RETRY_PULSE;
    }
    if (held) {
        return HDMI_HPD_RETRY_IDLE;
    }
    retry->waiting = false;
    retry->last = retry->steps % 2 ? HDMI_HPD_RETRY_BRIDGE_SETUP :
                                     HDMI_HPD_RETRY_PHY_RESET;
    retry->steps++;
    return retry->last;
}
