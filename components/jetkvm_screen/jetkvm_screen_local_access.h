#pragma once

#include <stdbool.h>

#include "lvgl.h"

/* Call once after ui_init(). */
void jetkvm_screen_local_access_init(void);

/* `enabled`: the stored setting. Returns true when the entry appeared or
 * went, so that the caller can tell the button code. */
bool jetkvm_screen_local_access_apply(bool enabled);

/* The entry, also while it is hidden. */
lv_obj_t *jetkvm_screen_local_access_entry(void);
