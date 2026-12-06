#include <errno.h>
#include <libubox/uloop.h>
#include <libubox/usock.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/files.h"
#include "core/result.h"
#include "core/storage.h"
#include "gold.h"
#include "install/install.h"
#include "install/migration.h"
#include "install/receipt.h"
#include "oxygen/connection.h"
#include "oxygen/network.h"
#include "oxygen/pairing.h"
#include "oxygen/setup.h"
#include "platform/device.h"
#include "platform/runtime.h"

enum {
    COMMAND_CAPACITY = 80,
    COMMAND_TIMEOUT_SECONDS = 5,
    CARRIER_INTERVAL_MS = 250,
    ATTACH_TIMEOUT_MS = 120000,
};

struct connection_signal {
    struct uloop_signal event;
    struct connection_server *server;
};

struct connection_server {
    struct uloop_fd listener;
    struct uloop_timeout carrier;
    struct uloop_timeout attach_timeout;
    struct connection_signal signals[3];
    struct connection *connection;
    bool attached;
    bool busy;
    int status;
};

static int display_management(bool installing) {
    const char *detail =
        installing
            ? "Updating your apps.\nKeep USB connected until Oxygen finishes."
            : "Manage your Kindle on your computer.\nUnplug USB to return to "
              "your library.";

    return display_status("Connected to Oxygen", detail, DISPLAY_IDLE);
}

static int display_management_waiting(void) {
    return display_status("Ready to connect",
                          "Connect USB and open Oxygen on your computer.\n"
                          "You can manage apps once it connects.",
                          DISPLAY_IDLE);
}

static const char *begin_apps(struct connection *connection) {
    if (connection->management) {
        return display_management(true)
                   ? "Cannot display app installation progress"
                   : NULL;
    }
    if (hold_awake()) {
        return "Cannot keep the Kindle awake";
    }
    return display_status("Setting up your Kindle",
                          "Installing your apps.\nKeep USB connected until Oxygen finishes.",
                          DISPLAY_CONNECT)
               ? "Cannot display app installation progress"
               : NULL;
}

static const char *end_apps(struct connection *connection, cJSON *reply) {
    if (connection->management) {
        if (display_management(false)) {
            return "Cannot display management status";
        }
    } else if (display_status("Setting up your Kindle",
                              "Finishing setup in Oxygen.\nKeep USB connected.",
                              DISPLAY_CONNECT)) {
        return "Cannot display setup progress";
    }
    cJSON *refresh = cJSON_AddObjectToObject(reply, "libraryRefresh");
    int status = refresh_library(connection->kindle4);

    reply_status("library", status ? "Library refresh failed" : NULL, refresh);
    return NULL;
}

static const char *handle_command(enum connection_action action,
                                  struct connection *connection,
                                  cJSON *reply,
                                  enum connection_disposition *disposition) {
    switch (action) {
    case COMMAND_CONNECTED:
        if (connection->management && display_management(false)) {
            return "Cannot display management status";
        }
        return NULL;
    case COMMAND_BEGIN_APPS:
        return begin_apps(connection);
    case COMMAND_END_APPS:
        return end_apps(connection, reply);
    case COMMAND_SETUP_FINISH:
        if (connection->management) {
            return "This is a management connection";
        }
        if (finish_setup(&connection->pairing)) {
            return "Setup cleanup failed; retry setup-finish";
        }
        cJSON_AddBoolToObject(reply, "finished", true);
        cJSON_AddBoolToObject(reply, "rebooting", true);
        return NULL;
    case COMMAND_MANAGEMENT_DISCONNECT:
    case COMMAND_CLOSE_MANAGEMENT:
        if (!connection->management) {
            return "Finish initial setup first";
        }
        cJSON_AddBoolToObject(reply, "disconnected", true);
        cJSON_AddBoolToObject(reply, "rebooting", false);
        *disposition = action == COMMAND_CLOSE_MANAGEMENT
                           ? CONNECTION_DISCONNECT
                           : CONNECTION_OPEN;
        return NULL;
    case COMMAND_CLOSE_SETUP:
        if (connection->management || !connection->pairing.finished) {
            return "Setup has not finished";
        }
        /* Oxygen has read setup-finish and acknowledged it by closing stdin. */
        *disposition = CONNECTION_REBOOT;
        return NULL;
    default:
        return "Unknown Oxygen connection request";
    }
}

static void reply_to_app(int socket_fd, struct connection *connection) {
    char command[COMMAND_CAPACITY];
    FILE *stream = connection_stream(socket_fd, COMMAND_TIMEOUT_SECONDS);
    cJSON *reply = NULL;
    char *line = NULL;
    enum connection_disposition disposition = CONNECTION_OPEN;

    if (!stream) {
        return;
    }
    if (read_connection_line(stream, sizeof(command), command)) {
        goto close_stream;
    }
    reply = cJSON_CreateObject();
    if (!reply) {
        goto close_stream;
    }
    const char *message = handle_command(parse_connection_action(command),
                                         connection,
                                         reply,
                                         &disposition);

    reply_status("setup", message, reply);
    cJSON_AddStringToObject(reply, "session", connection->pairing.session);
    line = cJSON_PrintUnformatted(reply);
    if (!line || write_connection_line(stream, line)) {
        disposition = CONNECTION_OPEN;
    }
close_stream:
    free(line);
    cJSON_Delete(reply);
    fclose(stream);
    if (disposition != CONNECTION_OPEN) {
        connection->disposition = disposition;
    }
}

static void stop_server(struct connection_server *server, int status) {
    server->status = status;
    server->connection->disposition = CONNECTION_DISCONNECT;
    if (!server->busy) {
        uloop_end();
    }
}

static void check_carrier(struct uloop_timeout *timeout) {
    struct connection_server *server =
        (void *)((char *)timeout - offsetof(struct connection_server, carrier));
    char carrier[16];

    if (!read_text("/sys/class/net/usb0/carrier", sizeof(carrier), carrier) &&
        carrier[0] == '1') {
        server->attached = true;
        uloop_timeout_cancel(&server->attach_timeout);
    } else if (server->attached) {
        stop_server(server, 0);
        return;
    }
    uloop_timeout_set(timeout, CARRIER_INTERVAL_MS);
}

static void attachment_expired(struct uloop_timeout *timeout) {
    struct connection_server *server =
        (void *)((char *)timeout -
                 offsetof(struct connection_server, attach_timeout));

    stop_server(server, -1);
}

static void handle_signal(struct uloop_signal *event) {
    struct connection_signal *handler = (void *)event;

    handler->server->connection->disposition = CONNECTION_DISCONNECT;
    uloop_end();
}

static void accept_command(struct uloop_fd *listener, unsigned events) {
    struct connection_server *server = (void *)listener;
    int socket_fd = accept(listener->fd, NULL, NULL);

    (void)events;
    if (socket_fd < 0) {
        if (errno != EINTR && errno != EAGAIN) {
            stop_server(server, -1);
        }
        return;
    }
    /* A command can run a subprocess in a nested loop. Do not dispatch
     * another command or carrier transition until its reply is flushed. */
    server->busy = true;
    uloop_fd_delete(listener);
    uloop_timeout_cancel(&server->carrier);
    reply_to_app(socket_fd, server->connection);
    server->busy = false;
    if (server->connection->disposition != CONNECTION_OPEN) {
        uloop_end();
        return;
    }
    if (uloop_fd_add(listener, ULOOP_READ)) {
        stop_server(server, -1);
        return;
    }
    uloop_timeout_set(&server->carrier, 0);
}

static int serve_connection(struct connection_server *server) {
    struct connection *connection = server->connection;

    if (uloop_fd_add(&server->listener, ULOOP_READ)) {
        return -1;
    }
    uloop_timeout_set(&server->carrier, 0);
    if (connection->management) {
        uloop_timeout_set(&server->attach_timeout, ATTACH_TIMEOUT_MS);
    }
    if (connection->disposition == CONNECTION_OPEN && uloop_run()) {
        server->status = -1;
    }
    uloop_timeout_cancel(&server->carrier);
    uloop_timeout_cancel(&server->attach_timeout);
    uloop_fd_delete(&server->listener);
    if (!connection->management && connection->pairing.finished) {
        connection->disposition = CONNECTION_REBOOT;
    }
    return server->status;
}

static int open_listener(const struct pairing *pairing, char path[PATH_MAX]) {
    if (connection_path(pairing, path) || remove_file(path)) {
        return -1;
    }
    int socket_fd =
        usock(USOCK_UNIX | USOCK_TCP | USOCK_SERVER | USOCK_NONBLOCK,
              path,
              NULL);

    if (socket_fd < 0) {
        return -1;
    }
    if (chmod(path, 0600)) {
        close(socket_fd);
        remove_file(path);
        return -1;
    }
    return socket_fd;
}

static int connection_result(const struct connection *connection,
                             const struct migration *installation,
                             const char *message) {
    cJSON *reply = installation && !message ? installation_reply(installation)
                                            : cJSON_CreateObject();

    if (!reply) {
        return 1;
    }
    if (!installation || message) {
        reply_status("connection", message, reply);
    }
    cJSON_AddStringToObject(reply, "session", connection->pairing.session);
    if (message) {
        if (installation) {
            cJSON_AddBoolToObject(reply, "nativeInstalled", true);
        }
    } else if (installation) {
        cJSON *transport = cJSON_AddObjectToObject(reply, "connection");

        cJSON_AddBoolToObject(transport, "success", true);
        cJSON_AddBoolToObject(transport, "ready", true);
        cJSON_AddStringToObject(transport,
                                "session",
                                connection->pairing.session);
    } else {
        cJSON_AddBoolToObject(reply, "ready", true);
    }
    return print_reply(reply);
}

static const char *prepare_connection(struct connection_server *server,
                                      bool installing,
                                      char socket_path[PATH_MAX]) {
    struct connection *connection = server->connection;

    if (hold_awake()) {
        return "Cannot keep the Kindle awake";
    }
    if (!connection->screen.manager &&
        hold_screen(connection->kindle4, &connection->screen)) {
        return "Cannot acquire the Kindle screen";
    }
    server->listener.fd = open_listener(&connection->pairing, socket_path);
    if (server->listener.fd < 0) {
        return "Cannot open the Oxygen listener";
    }
    const char *error =
        acquire_usb(&connection->pairing, installing, &connection->usb);

    if (error) {
        return error;
    }
    int status = connection->management
                     ? display_management_waiting()
                     : display_status("Continue in Oxygen",
                                      "Connect your Kindle to your computer.\n"
                                      "Choose and install your apps in Oxygen.",
                                      DISPLAY_CONNECT);

    return status ? "Cannot display connection status" : NULL;
}

int run_connection(const struct migration *installation,
                   struct connection *connection) {
    struct connection_server server = {
        .listener = {.fd = -1, .cb = accept_command},
        .carrier = {.cb = check_carrier},
        .attach_timeout = {.cb = attachment_expired},
        .signals = {{.event = {.signo = SIGINT, .cb = handle_signal}},
                    {.event = {.signo = SIGTERM, .cb = handle_signal}},
                    {.event = {.signo = SIGHUP, .cb = handle_signal}}},
        .connection = connection,
    };
    char socket_path[PATH_MAX];
    const char *error = NULL;
    int status = 1;

    for (size_t index = 0; index < ARRAY_SIZE(server.signals); index++) {
        server.signals[index].server = &server;
        uloop_signal_add(&server.signals[index].event);
    }
    error = prepare_connection(&server, installation != NULL, socket_path);
    if (error && !connection->resume && connection->screen.manager) {
        if (installation) {
            display_setup_error(error);
        } else {
            display_status("Oxygen needs a hand", error, DISPLAY_IDLE);
        }
    }
    status = connection_result(connection, installation, error);
    if (!status) {
        status = serve_connection(&server);
        if (status) {
            fputs("Oxygen connection failed\n", stderr);
        }
    }
    if (server.listener.fd >= 0) {
        close(server.listener.fd);
        remove_file(socket_path);
    }
    for (size_t index = 0; index < ARRAY_SIZE(server.signals); index++) {
        uloop_signal_delete(&server.signals[index].event);
    }
    return status;
}

int finish_connection(int status, struct connection *connection) {
    /* Publish and flush before USB can export the installation log. */
    fflush(stderr);
    if (*connection->screen.boot && release_screen(&connection->screen)) {
        status = 1;
    }
    if (*connection->usb.boot && release_usb(&connection->usb)) {
        status = 1;
    }
    release_awake();
    if (connection->disposition == CONNECTION_REBOOT && !status &&
        restart_kindle()) {
        status = 1;
    }
    return status;
}

static int start_connection(const struct device *device,
                            const struct inspection *inspection,
                            struct connection *connection) {
    static const char reboot_reply[] =
        "{\"success\":true,\"finished\":true,\"rebooting\":true}";

    if (recover_screen() || recover_usb()) {
        return failure("connection", "Cannot recover interrupted connection");
    }
    int found = load_pairing(device, NULL, &connection->pairing);

    if (found < 0) {
        return failure("pairing", "Invalid Oxygen pairing");
    }
    if (!found) {
        return connection->resume
                   ? puts("{\"success\":true}") == EOF
                   : failure("pairing", "Set up this Kindle with Oxygen first");
    }
    int pending = reboot_pending(&connection->pairing);

    if (pending < 0) {
        return failure("setup", "Invalid setup reboot record");
    }
    if (pending && connection->pairing.finished) {
        connection->disposition = CONNECTION_REBOOT;
        return puts(reboot_reply) == EOF || fflush(stdout) == EOF;
    }
    if (connection->resume && connection->pairing.finished) {
        return puts("{\"success\":true}") == EOF;
    }
    if (receipt_present(device) != 1 || !inspection->opkg ||
        !inspection->oxide) {
        return failure("setup", "Installation is incomplete; rerun bootstrap");
    }
    connection->kindle4 = inspection->kindle4;
    connection->management = connection->pairing.finished;
    return run_connection(NULL, connection);
}

static int run_oxygen_action(const struct device *device,
                             bool stopping,
                             int mounted,
                             struct connection *connection) {
    struct inspection info;

    if (inspect_device(device, &info)) {
        return failure("connection", "Cannot inspect installation mode");
    }
    if (info.minimal) {
        return connection->resume
                   ? puts("{\"success\":true}") == EOF
                   : failure("connection",
                             "Oxygen is disabled for minimal installations");
    }
    if (mounted < 0) {
        return failure("connection", "Cannot inspect user storage");
    }
    if (connection->resume && !mounted) {
        return puts("{\"success\":true}") == EOF;
    }
    if (stopping) {
        if (load_pairing(device, NULL, &connection->pairing) != 1) {
            return failure("pairing", "No valid Oxygen pairing");
        }
        return connection_command(device,
                                  &connection->pairing,
                                  "close-management");
    }
    return start_connection(device, &info, connection);
}

int oxygen(const struct device *device, const char *action) {
    struct connection connection = {.resume = !strcmp(action, "resume")};
    bool stopping = !strcmp(action, "stop");

    if (!connection.resume && !stopping && strcmp(action, "start")) {
        return failure("usage", "Expected oxygen start, resume or stop");
    }
    if (require_kindle(device)) {
        return failure("permission", "Oxygen requires root on a Kindle");
    }
    int mounted = mounted_userstore();

    /* Stop contacts the current owner. A deferred resume must also work
     * before Gold has created its lock directory. */
    if (stopping || mounted < 0 || (connection.resume && !mounted)) {
        return run_oxygen_action(device, stopping, mounted, &connection);
    }
    int lock = lock_operation(GOLD "/connection.lock");

    if (lock < 0) {
        return failure("connection", "An Oxygen connection is already running");
    }
    int status = run_oxygen_action(device, false, mounted, &connection);

    status = finish_connection(status, &connection);
    close(lock);
    return status;
}
