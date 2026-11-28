#include <errno.h>
#ifdef GOLD_DEVICE
#include <ereader_hal.h>
#endif

#include "platform/runtime.h"

#ifdef GOLD_DEVICE
enum {
    AWAKE_LEASE_SECONDS = 3600
};

static er_device *awake_device;

int hold_awake(void) {
    int status = 0;

    if (!awake_device) {
        status = er_open(&awake_device);
    }
    if (!status) {
        status = er_renew_awake(awake_device, AWAKE_LEASE_SECONDS);
    }
    if (status) {
        release_awake();
        errno = -status;
        return -1;
    }
    return 0;
}

void release_awake(void) {
    if (awake_device) {
        er_close(awake_device);
        awake_device = NULL;
    }
}
#else
int hold_awake(void) {
    errno = ENOSYS;
    return -1;
}

void release_awake(void) {
}
#endif
