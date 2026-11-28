#include <errno.h>
#include <libubox/uloop.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/result.h"
#include "gold.h"
#include "install/install.h"
#include "oxygen/connection.h"
#include "oxygen/pairing.h"
#include "oxygen/setup.h"
#include "platform/assets.h"
#include "platform/device.h"
#include "platform/firmware.h"
#include "platform/rootless.h"

enum operation {
    HELP,
    VERSION,
    INSPECT,
    PLAN,
    BOOTSTRAP,
    MIGRATE,
    DEVELOPMENT_KEY,
    REPAIR,
    PREPARE_RESET,
    OXYGEN,
    SETUP_STATUS,
    BEGIN_APPS,
    END_APPS,
    SETUP_FINISH,
    DISCONNECT,
    APPMGR_START,
};

enum {
    VARIABLE_ARGUMENTS = -1,
};

struct command {
    const char *name;
    enum operation operation;
    int arguments;
};

static const struct command commands[] = {
    {"help", HELP, 0},
    {"--help", HELP, 0},
    {"--version", VERSION, 0},
    {"inspect", INSPECT, 0},
    {"plan", PLAN, VARIABLE_ARGUMENTS},
    {"bootstrap", BOOTSTRAP, VARIABLE_ARGUMENTS},
    {"migrate", MIGRATE, VARIABLE_ARGUMENTS},
    {"development-key", DEVELOPMENT_KEY, 0},
    {"repair", REPAIR, 0},
    {"prepare-reset", PREPARE_RESET, 0},
    {"oxygen", OXYGEN, 1},
    {"setup-status", SETUP_STATUS, 1},
    {"begin-apps", BEGIN_APPS, 1},
    {"end-apps", END_APPS, 1},
    {"setup-finish", SETUP_FINISH, 1},
    {"management-disconnect", DISCONNECT, 1},
    {"appmgr-start", APPMGR_START, 0},
};

static int parse_install_request(int count,
                                 char **arguments,
                                 struct install_request *request) {
    *request = (struct install_request){0};
    for (int i = 0; i < count; i++) {
        if (!strcmp(arguments[i], "--minimal") && !request->mode.minimal) {
            request->mode.minimal = true;
        } else if (!strcmp(arguments[i], "--bundle") && i + 1 < count &&
                   !request->directory[0]) {
            const char *directory = arguments[++i];

            if (!*directory ||
                strlen(directory) >= sizeof(request->directory)) {
                return -1;
            }
            strcpy(request->directory, directory);
        } else {
            return -1;
        }
    }
    return request->directory[0] ? 0 : -1;
}

static int dispatch(const struct device *device,
                    const struct command *command,
                    int count,
                    char **arguments) {
    struct inspection info;
    struct install_request request;
    struct pairing pair;
    bool deferred;
    int found;

    switch (command->operation) {
    case HELP:
        puts("gold [--rootless] [--root DIRECTORY] COMMAND\n"
             "  inspect | repair\n"
             "  plan [--minimal] --bundle DIRECTORY\n"
             "  bootstrap [--minimal] --bundle DIRECTORY\n"
             "  migrate [--minimal] --bundle DIRECTORY\n"
             "  oxygen start|resume|stop | appmgr-start\n"
             "  setup-status | begin-apps | end-apps | setup-finish | "
             "management-disconnect  SESSION");

        return 0;
    case VERSION:
        return puts(GOLD_VERSION) == EOF;
    case INSPECT:
        if (inspect_device(device, &info)) {
            return failure("inspect", strerror(errno));
        }
        return print_reply(device_reply(device, &info));
    case DEVELOPMENT_KEY:
        return fputs(development_key, stdout) == EOF;
    case PLAN:
    case BOOTSTRAP:
    case MIGRATE:
        if (parse_install_request(count, arguments, &request)) {
            return failure("usage", "Expected [--minimal] --bundle DIRECTORY");
        }
        request.migration = command->operation == MIGRATE;
        return command->operation == PLAN ? plan(device, &request)
                                          : bootstrap(device, &request);
    case REPAIR:
        return repair_runtime(device, &deferred);
    case APPMGR_START:
        return appmgr_start(device);
    case PREPARE_RESET:
        return prepare_reset(device);
    case OXYGEN:
        return oxygen(device, arguments[0]);
    case SETUP_STATUS:
    case BEGIN_APPS:
    case END_APPS:
    case SETUP_FINISH:
    case DISCONNECT:
        found = load_pairing(device, arguments[0], &pair);

        if (found < 0) {
            return failure("pairing", "Cannot validate Oxygen pairing");
        }
        if (!found) {
            return failure("pairing", "No installed Oxygen pairing");
        }
        if (command->operation == SETUP_STATUS) {
            return setup_status(device, &pair);
        }
        return connection_command(device, &pair, command->name);
    }
    return failure("usage", "Unknown operation");
}

static int run_command(int argc, char **argv) {
    struct device device = {.root = "/"};
    int argument_index = 1;

    while (argument_index < argc) {
        if (!strcmp(argv[argument_index], "--rootless")) {
            device.rootless = true;
            argument_index++;
        } else if (!strcmp(argv[argument_index], "--root") &&
                   argument_index + 1 < argc) {
            if (!realpath(argv[argument_index + 1], device.root)) {
                return failure("root", strerror(errno));
            }
            argument_index += 2;
        } else {
            break;
        }
    }

    const char *name = argument_index < argc ? argv[argument_index++] : "help";

    for (size_t n = 0; n < ARRAY_SIZE(commands); n++) {
        const struct command *command = &commands[n];

        if (!strcmp(name, command->name) &&
            (command->arguments == VARIABLE_ARGUMENTS ||
             argc - argument_index == command->arguments)) {
            return dispatch(&device,
                            command,
                            argc - argument_index,
                            argv + argument_index);
        }
    }
    return failure("usage", "Unknown command or arguments");
}

static void interrupt_command(struct uloop_signal *signal) {
    (void)signal;
    uloop_end();
}

int main(int argc, char **argv) {
    struct uloop_signal signals[] = {
        {.signo = SIGINT, .cb = interrupt_command},
        {.signo = SIGTERM, .cb = interrupt_command},
        {.signo = SIGHUP, .cb = interrupt_command},
    };
    int status;

    if (uloop_init()) {
        return failure("runtime", "Cannot initialize the event loop");
    }
    for (size_t i = 0; i < ARRAY_SIZE(signals); i++) {
        uloop_signal_add(&signals[i]);
    }
    signal(SIGPIPE, SIG_IGN);
    status = run_command(argc, argv);
    release_awake();
    for (size_t i = 0; i < ARRAY_SIZE(signals); i++) {
        uloop_signal_delete(&signals[i]);
    }
    uloop_done();
    return status;
}
