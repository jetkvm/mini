#pragma once
#include "lwip/err.h"
#include "lwip/ip_addr.h"
#define LWIP_DNS_ADDRTYPE_IPV4 0
typedef void (*dns_found_callback)(const char *name, const ip_addr_t *address, void *arg);
err_t dns_gethostbyname_addrtype(const char *name, ip_addr_t *address, dns_found_callback found,
                                 void *arg, u8_t type);
