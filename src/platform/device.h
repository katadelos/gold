#ifndef GOLD_DEVICE_H
#define GOLD_DEVICE_H

#include <limits.h>
#include <stdbool.h>

#include "cJSON.h"

struct kernel_version {
    unsigned major;
    unsigned minor;
    unsigned patch;
};

struct device {
    char root[PATH_MAX];
    bool rootless;
};

struct inspection {
    char firmware[1024];
    char kernel[256];
    char oxide_version[256];
    const char *platform;
    bool kindle4;
    bool opkg;
    bool oxide;
    bool verified_root;
    bool rootless;
    bool minimal;
};

extern bool parse_kernel_version(const char *text,
                                 struct kernel_version *version);
extern int inspect_device(const struct device *device, struct inspection *info);
extern cJSON *device_reply(const struct device *device,
                           const struct inspection *info);
extern int require_kindle(const struct device *device);
extern int mounted_userstore(void);

#endif
