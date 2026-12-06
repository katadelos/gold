#ifndef GOLD_CONNECTION_H
#define GOLD_CONNECTION_H
#include <stdio.h>

#include "install/migration.h"
#include "oxygen/network.h"
#include "oxygen/pairing.h"
#include "platform/runtime.h"

enum connection_action {
    COMMAND_UNKNOWN,
    COMMAND_CONNECTED,
    COMMAND_BEGIN_APPS,
    COMMAND_END_APPS,
    COMMAND_SETUP_FINISH,
    COMMAND_MANAGEMENT_DISCONNECT,
    COMMAND_CLOSE_SETUP,
    COMMAND_CLOSE_MANAGEMENT,
};

enum connection_disposition {
    CONNECTION_OPEN,
    CONNECTION_DISCONNECT,
    CONNECTION_REBOOT,
};

struct connection {
    struct pairing pairing;
    struct screen screen;
    struct usb_connection usb;
    bool kindle4;
    bool management;
    bool resume;
    enum connection_disposition disposition;
};

extern enum connection_action parse_connection_action(const char *name);

extern int connection_path(const struct pairing *pairing, char path[PATH_MAX]);
extern FILE *connection_stream(int socket_fd, unsigned timeout_seconds);
extern int read_connection_line(FILE *stream, size_t capacity, char *line);
extern int write_connection_line(FILE *stream, const char *line);
extern void announce_connection(const struct pairing *pairing);

/* Serve while the caller retains ownership of the screen and USB. */
extern int run_connection(const struct migration *installation,
                          struct connection *connection);
/* Release acquired resources, then perform any requested setup reboot. */
extern int finish_connection(int status, struct connection *connection);
extern int connection_command(const struct device *device,
                              const struct pairing *pairing,
                              const char *command);
extern int oxygen(const struct device *device, const char *action);
#endif
