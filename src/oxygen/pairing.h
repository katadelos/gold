#ifndef GOLD_PAIRING_H
#define GOLD_PAIRING_H
#include "gold.h"
#include "platform/device.h"

enum {
    PAIRING_SESSION_LENGTH = 32
};

struct pairing {
    char session[PAIRING_SESSION_LENGTH + 1];
    char public_key[128];
    bool finished;
};

extern bool valid_pairing_session(const char *session);

extern int read_pairing_file(const char *path, struct pairing *pairing);
extern int load_pairing(const struct device *device,
                        const char *expected,
                        struct pairing *pairing);
extern int save_pairing(const struct pairing *pairing);
extern int stage_pairing(const struct pairing *pairing);
extern int publish_pairing(const struct pairing *pairing);

#endif
