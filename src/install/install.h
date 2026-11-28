#ifndef GOLD_INSTALL_H
#define GOLD_INSTALL_H

#include "install/migration.h"
#include "install/receipt.h"

extern int bootstrap(const struct device *device,
                     const struct install_request *request);
extern int plan(const struct device *device,
                const struct install_request *request);
extern int repair_runtime(const struct device *device, bool *deferred);
extern cJSON *installation_reply(const struct migration *migration);

#endif
