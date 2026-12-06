#include <errno.h>
#include <fcntl.h>
#include <libubox/usock.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/json.h"
#include "core/result.h"
#include "gold.h"
#include "oxygen/connection.h"
#include "oxygen/pairing.h"
#include "platform/device.h"

enum {
    REPLY_CAPACITY = 16384,
    REQUEST_TIMEOUT_SECONDS = 120,
    ANNOUNCE_TIMEOUT_SECONDS = 5
};

struct connection_request {
    const char *name;
    enum connection_action close_action;
};

static const struct connection_request requests[] = {
    [COMMAND_CONNECTED] = {"connected", COMMAND_UNKNOWN},
    [COMMAND_BEGIN_APPS] = {"begin-apps", COMMAND_UNKNOWN},
    [COMMAND_END_APPS] = {"end-apps", COMMAND_UNKNOWN},
    [COMMAND_SETUP_FINISH] = {"setup-finish", COMMAND_CLOSE_SETUP},
    [COMMAND_MANAGEMENT_DISCONNECT] = {"management-disconnect",
                                       COMMAND_CLOSE_MANAGEMENT},
    [COMMAND_CLOSE_SETUP] = {"close-setup", COMMAND_UNKNOWN},
    [COMMAND_CLOSE_MANAGEMENT] = {"close-management", COMMAND_UNKNOWN},
};

enum connection_action parse_connection_action(const char *name) {
    for (size_t index = 1; index < ARRAY_SIZE(requests); index++) {
        if (!strcmp(name, requests[index].name)) {
            return (enum connection_action)index;
        }
    }
    return COMMAND_UNKNOWN;
}

int connection_path(const struct pairing *pairing, char path[PATH_MAX]) {
    int length =
        snprintf(path, PATH_MAX, GOLD "/oxygen-%s.sock", pairing->session);

    if (length < 0 || length >= PATH_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

FILE *connection_stream(int socket_fd, unsigned timeout_seconds) {
    struct timeval timeout = {.tv_sec = timeout_seconds};
    int flags = fcntl(socket_fd, F_GETFL);
    FILE *stream = NULL;

    if (flags >= 0 && !fcntl(socket_fd, F_SETFL, flags & ~O_NONBLOCK) &&
        !fcntl(socket_fd, F_SETFD, FD_CLOEXEC) &&
        !setsockopt(socket_fd,
                    SOL_SOCKET,
                    SO_RCVTIMEO,
                    &timeout,
                    sizeof(timeout)) &&
        !setsockopt(socket_fd,
                    SOL_SOCKET,
                    SO_SNDTIMEO,
                    &timeout,
                    sizeof(timeout))) {
        stream = fdopen(socket_fd, "r");
    }
    if (!stream) {
        close(socket_fd);
    }
    return stream;
}

int read_connection_line(FILE *stream, size_t capacity, char *line) {
    char *newline;

    memset(line, 0, capacity);
    if (!fgets(line, (int)capacity, stream)) {
        if (feof(stream)) {
            errno = EPIPE;
        }
        return -1;
    }
    newline = memchr(line, '\n', capacity);

    if (!newline || memchr(line, 0, (size_t)(newline - line))) {
        errno = EINVAL;
        return -1;
    }
    *newline = 0;
    return 0;
}

int write_connection_line(FILE *stream, const char *line) {
    int length = dprintf(fileno(stream), "%s\n", line);

    return length < 0 || (size_t)length != strlen(line) + 1 ? -1 : 0;
}

static cJSON *request_connection(const struct pairing *pairing,
                                 enum connection_action action,
                                 unsigned timeout_seconds) {
    char path[PATH_MAX];
    char line[REPLY_CAPACITY];
    cJSON *reply = NULL;

    if (action == COMMAND_UNKNOWN) {
        errno = EINVAL;
        return NULL;
    }
    if (connection_path(pairing, path)) {
        return NULL;
    }
    int socket_fd = usock(USOCK_UNIX | USOCK_TCP, path, NULL);

    if (socket_fd < 0) {
        return NULL;
    }
    FILE *stream = connection_stream(socket_fd, timeout_seconds);

    if (!stream) {
        return NULL;
    }
    if (write_connection_line(stream, requests[action].name) ||
        read_connection_line(stream, sizeof(line), line)) {
        goto close_stream;
    }
    reply = parse_json_object(line);
close_stream:
    fclose(stream);
    return reply;
}

void announce_connection(const struct pairing *pairing) {
    cJSON *reply = request_connection(pairing,
                                      COMMAND_CONNECTED,
                                      ANNOUNCE_TIMEOUT_SECONDS);

    cJSON_Delete(reply);
}

int connection_command(const struct device *device,
                       const struct pairing *pairing,
                       const char *command) {
    if (require_kindle(device)) {
        return failure("permission",
                       "Connection commands require root on a Kindle");
    }
    enum connection_action action = parse_connection_action(command);
    cJSON *reply =
        request_connection(pairing, action, REQUEST_TIMEOUT_SECONDS);

    if (!reply) {
        return failure("connection", strerror(errno));
    }
    int status = print_reply(reply);

    if (status) {
        return status;
    }
    action = requests[action].close_action;
    if (action == COMMAND_UNKNOWN) {
        return 0;
    }

    /* Oxygen keeps stdin open until it has consumed the flushed result.
     * The connection owner may take down the transport after that
     * acknowledgement. */
    if (getchar() != EOF || ferror(stdin)) {
        return 1;
    }
    reply = request_connection(pairing, action, REQUEST_TIMEOUT_SECONDS);
    status = !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply, "success"));
    if (status) {
        fprintf(stderr, "Could not close the Oxygen connection\n");
    }
    cJSON_Delete(reply);
    return status;
}
