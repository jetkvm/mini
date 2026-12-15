#pragma once

#include <stdbool.h>

#include "lvgl.h"

void jetkvm_screen_local_access_init(void);

bool jetkvm_screen_local_access_apply(bool enabled);

lv_obj_t *jetkvm_screen_local_access_entry(void);
