#pragma once
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
struct netif *ip4_route_src_hook(const ip4_addr_t *src, const ip4_addr_t *dest);
