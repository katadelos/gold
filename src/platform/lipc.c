#include <dlfcn.h>
#include <errno.h>
#include <openlipc.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "platform/lipc.h"

struct lipc_client {
    void *library;
    LIPC *handle;
    LIPC *(*open)(void);
    LIPC *(*open_named)(const char *, LIPCcode *);
    void (*close)(LIPC *);
    LIPCcode (*get_int)(LIPC *, const char *, const char *, int *);
    LIPCcode (*set_int)(LIPC *, const char *, const char *, int);
    LIPCcode (*set_string)(LIPC *, const char *, const char *, const char *);
    LIPCcode (*send)(LIPC *, const char *);
};

enum {
    EVENT_RETRY_LIMIT = 3,
    EVENT_RETRY_SECONDS = 1
};

static struct lipc_client client;

static void close_client(void) {
    client.close(client.handle);
    client.handle = NULL;
    /* LIPC retains thread cleanup callbacks. Its library stays mapped. */
}

static int load_symbol(const char *name, void *function) {
    void *symbol = dlsym(client.library, name);

    if (!symbol) {
        fprintf(stderr, "Load Kindle LIPC %s: %s\n", name, dlerror());
        errno = ENOSYS;
        return -1;
    }
    /* POSIX dlsym supports function pointers; memcpy avoids C cast warnings. */
    _Static_assert(sizeof(client.open) == sizeof(symbol), "LIPC pointer size");
    memcpy(function, &symbol, sizeof(symbol));
    return 0;
}

static int open_client(void) {
    if (client.handle) {
        return 0;
    }
    if (!client.library) {
        client.library = dlopen("liblipc.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (!client.library) {
        fprintf(stderr, "Load Kindle LIPC: %s\n", dlerror());
        errno = ENOSYS;
        return -1;
    }
    if (load_symbol("LipcOpenNoName", &client.open) ||
        load_symbol("LipcOpenEx", &client.open_named) ||
        load_symbol("LipcClose", &client.close) ||
        load_symbol("LipcGetIntProperty", &client.get_int) ||
        load_symbol("LipcSetIntProperty", &client.set_int) ||
        load_symbol("LipcSetStringProperty", &client.set_string) ||
        load_symbol("LipcCreateAndSendEvent", &client.send)) {
        return -1;
    }
    client.handle = client.open();
    if (!client.handle) {
        errno = EIO;
        return -1;
    }
    if (atexit(close_client)) {
        close_client();
        errno = ENOMEM;
        return -1;
    }
    return 0;
}

static int check_result(LIPCcode status,
                        const char *service,
                        const char *name) {
    if (status == LIPC_OK) {
        return 0;
    }
    fprintf(stderr, "LIPC %s.%s failed (%d)\n", service, name, status);
    errno = status == LIPC_ERROR_TIMED_OUT ? ETIMEDOUT : EIO;
    return -1;
}

int get_property(const char *service, const char *property, int *value) {
    if (open_client()) {
        return -1;
    }
    return check_result(client.get_int(client.handle, service, property, value),
                        service,
                        property);
}

int set_property(const char *service, const char *property, int value) {
    if (open_client()) {
        return -1;
    }
    return check_result(client.set_int(client.handle, service, property, value),
                        service,
                        property);
}

int set_text_property(const char *service,
                      const char *property,
                      const char *value) {
    if (open_client()) {
        return -1;
    }
    return check_result(
        client.set_string(client.handle, service, property, value),
        service,
        property);
}

static LIPCcode publish_event(const char *source, const char *event) {
    LIPCcode status = LIPC_OK;
    LIPC *publisher = client.open_named(source, &status);

    if (!publisher) {
        return status == LIPC_OK ? LIPC_ERROR_INVALID_HANDLE : status;
    }
    status = client.send(publisher, event);
    client.close(publisher);
    return status;
}

int send_event(const char *source, const char *event) {
    if (open_client()) {
        return -1;
    }
    for (unsigned attempt = 0;; attempt++) {
        LIPCcode status = publish_event(source, event);
        struct timespec delay = {.tv_sec = EVENT_RETRY_SECONDS};

        /* Firmware retries temporary event-source name collisions. */
        if (status != LIPC_ERROR_DUPLICATE_SERVICE_NAME ||
            attempt == EVENT_RETRY_LIMIT) {
            return check_result(status, source, event);
        }
        while (nanosleep(&delay, &delay) && errno == EINTR) {
        }
    }
}
