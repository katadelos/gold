#ifndef GOLD_INTEGRATION_H
#define GOLD_INTEGRATION_H

#include "gold.h"

struct bundle;

struct integration_config {
    struct installation_mode mode;
    bool kindle4;
};

extern int install_payload(const struct bundle *bundle);
extern int restore_payload(const struct bundle *bundle);
extern int restore_integration(const struct integration_config *config);
extern const char *configure_integration(
    const struct integration_config *config,
    bool installing);

#endif
