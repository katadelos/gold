#ifndef GOLD_REGISTRY_H
#define GOLD_REGISTRY_H

#include <stdbool.h>

struct device;

extern int disable_ads(bool kindle4);
extern int replace_scriptlets(void);
extern int install_appmgr_hook(void);
extern int registry_has_kmc(const struct device *device);
extern int remove_kmc_registry(void);

#endif
