#ifndef GOLD_MIGRATION_H
#define GOLD_MIGRATION_H

#include <stdbool.h>

#include "cJSON.h"

struct device;
struct inspection;

enum migration_state {
    MIGRATION_NOT_NEEDED,
    MIGRATION_PENDING,
    MIGRATION_RUNNING,
    MIGRATION_COMPLETE,
};

struct migration {
    enum migration_state state;
    bool detected;
    bool recorded;
    bool rootless;
};

extern int inspect_migration(const struct device *device,
                             const struct inspection *info,
                             struct migration *migration);
extern cJSON *migration_reply(const struct migration *migration);
extern bool migration_required(const struct migration *migration);
extern int preflight_kmc(void);
extern int migrate_kmc(struct migration *migration);

#endif
