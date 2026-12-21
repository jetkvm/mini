#pragma once
#include "lwip/err.h"
err_t tcpip_callback(void (*function)(void *), void *arg);
