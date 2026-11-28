#ifndef GOLD_BUNDLE_H
#define GOLD_BUNDLE_H
#include <sys/types.h>

#include "gold.h"
#include "platform/device.h"

struct payload_file {
    const char *source;
    const char *destination;
    mode_t mode;
};

/* Manifest strings are borrowed until close_bundle(). */
struct bundle {
    int directory;
    bool minimal;
    cJSON *manifest;
    const char *version;
    const char *platform;
    const char *integration;
    const char *minimum_kernel;
    unsigned sdk_timeout;
    struct payload_file *files;
    size_t count;
};

extern const char *open_bundle(const char *path,
                               bool minimal,
                               struct bundle *bundle);
extern void close_bundle(struct bundle *bundle);
extern bool relative_path(const char *path);
extern int bundle_file(int directory, const char *name);
extern const char *read_manifest(struct bundle *bundle);
extern const char *check_firmware(const struct inspection *info,
                                  const struct bundle *bundle);
#endif
