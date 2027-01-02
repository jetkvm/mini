#pragma once

#include "jetkvm_control.h"

typedef enum {
    JETKVM_HID_INPUT_SUBMIT_ACCEPTED = 0,
    JETKVM_HID_INPUT_SUBMIT_QUEUE_FULL,
    JETKVM_HID_INPUT_SUBMIT_BACKPRESSURE,
} jetkvm_hid_input_submit_result_t;

jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_event(
    uint32_t generation, const jetkvm_hidrpc_event_t *event);
jetkvm_hid_input_submit_result_t jetkvm_hid_input_submit_movement(
    uint32_t generation, const jetkvm_hidrpc_event_t *event);
bool jetkvm_hid_input_get_keyboard_led_state(jetkvm_keyboard_led_state_t *state, void *ctx);
