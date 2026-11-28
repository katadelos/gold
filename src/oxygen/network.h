#ifndef GOLD_NETWORK_H
#define GOLD_NETWORK_H
#include "oxygen/pairing.h"

struct usb_connection {
    char owner[48];
    char boot[64];
    bool reserved;
    bool started_ssh;
    bool owns_dhcp;
};

extern const char *acquire_usb(const struct pairing *pairing,
                               bool installing,
                               struct usb_connection *usb);
extern int release_usb(struct usb_connection *usb);
extern int reserve_usb(struct usb_connection *usb);
extern int recover_usb(void);
#endif
