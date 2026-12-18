#pragma once
#include <stdbool.h>

struct netif {
    bool up;
};

#define netif_is_up(netif) ((netif)->up)
