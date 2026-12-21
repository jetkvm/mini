#pragma once
#include "../../../jetkvm_tailscale/tests/lwip_host/lwipopts.h"
/* As ESP-IDF sets them for the device. */
#undef LWIP_TCP
#define LWIP_TCP 1
#undef LWIP_DNS
#define LWIP_DNS 1
#define MEM_ALIGNMENT 4
#define LWIP_HOOK_FILENAME "route_hook.h"
#define LWIP_HOOK_IP4_ROUTE_SRC ip4_route_src_hook
