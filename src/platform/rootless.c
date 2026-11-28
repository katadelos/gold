#include <libubox/uloop.h>
#include <signal.h>
#include <stdio.h>

#include "core/result.h"
#include "gold.h"
#include "install/install.h"
#include "oxygen/connection.h"
#include "platform/device.h"
#include "platform/lipc.h"
#include "platform/rootless.h"

enum {
    USERSTORE_POLL_MS = 1000,
};

struct appmgr_signal {
    struct uloop_signal event;
    bool *stopping;
};

static void stop_appmgr(struct uloop_signal *event) {
    struct appmgr_signal *signal = (void *)event;

    *signal->stopping = true;
    uloop_end();
}

static int wait_for_userstore(const bool *stopping) {
    int mounted = 0;

    while (!*stopping && !(mounted = mounted_userstore())) {
        if (uloop_run_timeout(USERSTORE_POLL_MS)) {
            return -1;
        }
    }
    return mounted < 0 ? -1 : 0;
}

static int resume_rootless(const struct device *device, const bool *stopping) {
    bool deferred;

    while (!*stopping) {
        int status = repair_runtime(device, &deferred);

        if (status || *stopping) {
            return status;
        }
        if (!deferred) {
            return oxygen(device, "resume");
        }
        if (wait_for_userstore(stopping)) {
            return failure("boot", "Cannot wait for user storage");
        }
    }
    return 0;
}

int appmgr_start(const struct device *device) {
    bool stopping = false;
    struct appmgr_signal signals[] = {
        {.event = {.signo = SIGINT, .cb = stop_appmgr}, .stopping = &stopping},
        {.event = {.signo = SIGTERM, .cb = stop_appmgr}, .stopping = &stopping},
        {.event = {.signo = SIGHUP, .cb = stop_appmgr}, .stopping = &stopping},
    };
    struct device rootless = *device;
    int status;

    if (require_kindle(device)) {
        return failure("boot", "Application startup requires a Kindle");
    }
    /* appmgr waits for this before continuing Home startup. A repair error
     * must neither block Home nor terminate its tracked KPP process. */
    if (set_text_property("com.lab126.appmgrd",
                          "runresult",
                          "0:com.lab126.KPPMainApp")) {
        return failure("boot", "Cannot acknowledge application startup");
    }
    for (size_t i = 0; i < ARRAY_SIZE(signals); i++) {
        uloop_signal_add(&signals[i].event);
    }
    rootless.rootless = true;
    status = resume_rootless(&rootless, &stopping);
    fflush(stdout);
    fflush(stderr);
    /* Normal repair and Oxygen completion end their nested loops. Remain
     * appmgr's tracked process until appmgr shuts us down. */
    if (!stopping && uloop_run()) {
        status = 1;
    }
    for (size_t i = 0; i < ARRAY_SIZE(signals); i++) {
        uloop_signal_delete(&signals[i].event);
    }
    return status;
}
