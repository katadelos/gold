#ifndef GOLD_H
#define GOLD_H

#include <libubox/utils.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

#define GOLD "/var/local/gold"
#define SDK "/mnt/us/.eink-sdk"

struct installation_mode {
    bool rootless;
    bool minimal;
};

#endif
