#ifndef GOLD_SETUP_H
#define GOLD_SETUP_H
#include "oxygen/pairing.h"
#include "platform/runtime.h"

extern int setup_status(const struct device *device,
                        const struct pairing *pairing);
extern int finish_setup(struct pairing *pairing);
extern int reboot_pending(const struct pairing *pairing);
#endif
