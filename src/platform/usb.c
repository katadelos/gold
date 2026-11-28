#include <errno.h>
#include <time.h>
#include <unistd.h>

#include "gold.h"
#include "platform/lipc.h"
#include "platform/runtime.h"

enum {
    USB_POLL_NANOSECONDS = 250000000,
    USB_POLL_ATTEMPTS = 120,
    USB_SETTLED_POLLS = 4,
};

int set_usb_mode(int mode) {
    struct timespec delay = {.tv_nsec = USB_POLL_NANOSECONDS};
    unsigned settled = 0;

    if (mode != 0 && mode != 1) {
        errno = EINVAL;
        return -1;
    }
    if (set_property("com.lab126.volumd", "useUsbForNetwork", mode) ||
        send_event("com.lab126.hal", "usbUnconfigured")) {
        return -1;
    }
    nanosleep(&delay, NULL);
    if (send_event("com.lab126.hal", "usbPlugOut")) {
        return -1;
    }
    for (unsigned attempt = 0; attempt < USB_POLL_ATTEMPTS; attempt++) {
        bool network = access("/sys/class/net/usb0", F_OK) == 0;

        if (!network && errno != ENOENT) {
            return -1;
        }
        settled = network == !!mode ? settled + 1 : 0;
        if (settled == USB_SETTLED_POLLS) {
            return 0;
        }
        nanosleep(&delay, NULL);
    }
    errno = ETIMEDOUT;
    return -1;
}
