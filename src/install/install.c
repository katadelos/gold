#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/files.h"
#include "core/process.h"
#include "core/result.h"
#include "core/storage.h"
#include "gold.h"
#include "install/bundle.h"
#include "install/install.h"
#include "install/migration.h"
#include "install/receipt.h"
#include "oxygen/connection.h"
#include "oxygen/network.h"
#include "oxygen/pairing.h"
#include "oxygen/setup.h"
#include "platform/device.h"
#include "platform/firmware.h"
#include "platform/integration.h"
#include "platform/registry.h"
#include "platform/runtime.h"

enum pairing_request {
    PAIRING_ABSENT,
    PAIRING_NEW,
    PAIRING_RESUME,
};

enum setup_action {
    SETUP_INSTALL,
    SETUP_CONNECT,
    SETUP_FINISH,
};

struct installer {
    const struct device *device;
    struct install_request request;
    struct bundle bundle;
    struct inspection installed;
    struct integration_config integration;
    struct migration migration;
    struct connection connection;
    enum pairing_request pairing;
    int connection_lock, install_lock;
    enum setup_action action;
};

struct sdk_progress {
    const struct installer *installer;
    char line[256];
    size_t used;
    time_t last_update;
    bool shown;
    bool display_failed;
};

static void progress(const char *stage, const char *message) {
    cJSON *record = cJSON_CreateObject();

    if (!record) {
        return;
    }
    cJSON_AddStringToObject(record, "stage", stage);
    cJSON_AddStringToObject(record, "message", message);
    char *line = cJSON_PrintUnformatted(record);

    if (line) {
        fprintf(stderr, "%s\n", line);
        free(line);
    }
    cJSON_Delete(record);
}

cJSON *installation_reply(const struct migration *migration) {
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "success", true);
    cJSON_AddBoolToObject(reply, "rebootRequired", true);
    cJSON_AddBoolToObject(reply, "crashRecovery", false);
    cJSON_AddBoolToObject(reply, "firmwareUpdatePersistenceVerified", false);
    cJSON_AddBoolToObject(reply, "rootless", migration->rootless);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(reply, "migrations"),
                         migration_reply(migration));

    return reply;
}

static const char *read_setup_pairing(struct installer *installer) {
    const struct device *device = installer->device;
    struct pairing *pair = &installer->connection.pairing;
    char path[PATH_MAX];
    struct pairing previous;

    if (join_path(installer->request.directory, "oxygen.json", path)) {
        return "Pairing path is too long";
    }
    int staged = read_pairing_file(path, pair);
    int installed = load_pairing(device, NULL, &previous);

    if (staged < 0 || installed < 0) {
        return "Invalid Oxygen pairing record";
    }
    bool same = staged && installed && !strcmp(pair->session, previous.session);

    if (same && strcmp(pair->public_key, previous.public_key)) {
        return "The staged pairing key has changed";
    }
    if (installed && !previous.finished && !same &&
        !installer->installed.minimal) {
        return "Finish the existing Oxygen setup first";
    }
    if (same) {
        pair->finished = previous.finished;
    }
    if (!staged) {
        installer->pairing = PAIRING_ABSENT;
    } else if (same) {
        installer->pairing = PAIRING_RESUME;
    } else {
        installer->pairing = PAIRING_NEW;
    }
    return NULL;
}

static int install_progress(const struct installer *installer,
                            const char *stage,
                            const char *message,
                            const char *detail) {
    progress(stage, message);

    if (installer->pairing == PAIRING_ABSENT) {
        return 0;
    }
    return display_status("Setting up your Kindle", detail, DISPLAY_INSTALL);
}

static void show_sdk_package(struct sdk_progress *state) {
    char package[81];
    char detail[256];
    struct timespec now;

    if (state->installer->pairing == PAIRING_ABSENT ||
        state->display_failed ||
        (sscanf(state->line, "Installing %80[a-zA-Z0-9+._-]", package) != 1 &&
         sscanf(state->line, "Configuring %80[a-zA-Z0-9+._-]", package) != 1)) {
        return;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &now)) {
        return;
    }
    if (state->shown && now.tv_sec - state->last_update < 1) {
        return;
    }
    snprintf(detail,
             sizeof(detail),
             "%s %s\n\nThis may take a few minutes.",
             !strncmp(state->line, "Installing ", 11) ? "Installing"
                                                       : "Setting up",
             package);
    state->display_failed =
        display_status("Setting up your Kindle", detail, DISPLAY_INSTALL) != 0;
    state->last_update = now.tv_sec;
    state->shown = true;
}

static void sdk_output(const char *bytes, size_t count, void *user) {
    struct sdk_progress *state = user;

    fwrite(bytes, 1, count, stderr);
    for (size_t i = 0; i < count; i++) {
        char character = bytes[i];

        if (character == '\n' || character == '\r') {
            state->line[state->used] = 0;
            show_sdk_package(state);
            state->used = 0;
        } else if (state->used < sizeof(state->line) - 1) {
            state->line[state->used++] = character;
        }
    }
}

static const char *install_sdk(const struct installer *installer) {
    char sdk[PATH_MAX], script[PATH_MAX];
    char *arguments[] = {"/bin/sh", script, "--offline", sdk, NULL};
    struct sdk_progress state = {.installer = installer};

    if (join_path(installer->request.directory, "sdk", sdk) ||
        join_path(sdk, "install", script)) {
        return "SDK path is too long";
    }
    if (install_progress(installer,
                         "packages",
                         "Installing the offline SDK",
                         "Installing the offline SDK.")) {
        return "Cannot display installation progress";
    }
    /* KMC remains usable if the offline SDK fails or power is lost here. */
    if (run_program_stream_timeout(arguments,
                                   installer->bundle.sdk_timeout,
                                   sdk_output,
                                   &state)) {
        return "Offline SDK installation failed";
    }
    if (state.display_failed) {
        return "Cannot display installation progress";
    }
    return mounted_userstore() == 1 ? NULL : "User storage became unavailable";
}

static const char *install_integration(struct installer *installer) {
    const struct integration_config *config = &installer->integration;
    const char *error;

    if (install_progress(installer,
                         "bootstrap",
                         "Installing firmware integration",
                         "Setting up the library and device controls.")) {
        return "Cannot display installation progress";
    }
    error = configure_integration(config, true);
    if (error) {
        return error;
    }
    if (disable_ads(config->kindle4)) {
        return "Cannot disable advertising";
    }
    if (start_oxide(config->kindle4, true)) {
        return "Oxide startup failed";
    }
    if (migration_required(&installer->migration) &&
        install_progress(installer,
                         "migration",
                         "Removing previous KMC integration",
                         "Removing previous device integration.")) {
        return "Cannot display migration progress";
    }
    if (migrate_kmc(&installer->migration)) {
        return "KMC migration failed";
    }
    if (!config->mode.rootless && install_reset_hook()) {
        return "Cannot install factory reset cleanup";
    }
    return NULL;
}

static const char *install_native(struct installer *installer) {
    struct root_mount root;
    struct inspection info;
    const char *error;

    if (install_payload(&installer->bundle)) {
        return "Cannot install Gold payload";
    }
    /* Publish the writable boot hook before the SDK runs. An interrupted
     * rootless install can then resume from its recorded bundle at boot. */
    if (installer->integration.mode.rootless &&
        restore_integration(&installer->integration)) {
        return "Cannot install application startup integration";
    }
    if (enable_userstore_exec()) {
        return "Cannot enable executable user storage";
    }
    error = installer->request.mode.minimal ? NULL : install_sdk(installer);
    if (error) {
        return error;
    }
    if (open_firmware(installer->integration.mode.rootless, &root)) {
        return "Cannot remount firmware writable";
    }
    error = install_integration(installer);
    error = finish_firmware(error, &root);
    if (error) {
        return error;
    }
    if (inspect_device(installer->device, &info) || !info.oxide ||
        (!installer->request.mode.minimal && !info.opkg)) {
        return "Installed components are unavailable";
    }
    return publish_receipt(&installer->bundle, &installer->request.mode)
               ? "Cannot publish installation receipt"
               : NULL;
}

static const char *open_installer(const char *directory,
                                  struct installer *installer) {
    const struct device *device = installer->device;
    const char *error;

    if (!realpath(directory, installer->request.directory)) {
        return strerror(errno);
    }
    if (mounted_userstore() != 1) {
        return "Mount user storage before installation";
    }
    if (inspect_device(device, &installer->installed)) {
        return "Cannot inspect device";
    }
    installer->request.mode.rootless = installer->installed.rootless;
    installer->integration = (struct integration_config){
        .mode = installer->request.mode,
        .kindle4 = installer->installed.kindle4,
    };
    if (file_present(device, "/etc/upstart/.kppmods") != 0) {
        return "Temporary KPP boot configuration is active";
    }
    error = open_bundle(installer->request.directory,
                        installer->request.mode.minimal,
                        &installer->bundle);

    if (error) {
        return error;
    }
    error = check_firmware(&installer->installed, &installer->bundle);

    if (error) {
        return error;
    }
    if (make_directory(GOLD, 0755)) {
        return "Cannot create installation directory";
    }
    installer->connection_lock = lock_operation(GOLD "/connection.lock");

    if (installer->connection_lock < 0) {
        return "Another connection owns the Kindle";
    }
    installer->install_lock = lock_operation(GOLD "/bootstrap.lock");

    return installer->install_lock < 0 ? "Another installer is running" : NULL;
}

static const char *inspect_setup(struct installer *installer) {
    const struct device *device = installer->device;
    struct connection *connection = &installer->connection;
    const char *error;
    int complete;

    if (inspect_migration(device,
                          &installer->installed,
                          &installer->migration)) {
        return "Cannot inspect KMC migration";
    }
    if (installer->request.migration && !installer->migration.detected &&
        !installer->migration.recorded) {
        return "KMC was not detected";
    }
    if (recover_screen() || recover_usb()) {
        return "Cannot recover the interrupted connection";
    }
    if (installer->request.mode.minimal) {
        return NULL;
    }
    error = read_setup_pairing(installer);

    if (error) {
        return error;
    }
    complete = receipt_present(device);

    if (complete < 0) {
        return "Invalid installation receipt";
    }
    connection->kindle4 = installer->installed.kindle4;
    connection->management = connection->pairing.finished;
    installer->action = SETUP_INSTALL;
    if (installer->pairing == PAIRING_RESUME && complete &&
        !installer->installed.minimal) {
        installer->action =
            connection->management ? SETUP_FINISH : SETUP_CONNECT;
    }

    return NULL;
}

static const char *prepare_installation(struct installer *installer) {
    struct connection *connection = &installer->connection;

    if (hold_awake()) {
        return "Cannot keep the Kindle awake";
    }
    if (installer->pairing != PAIRING_ABSENT) {
        if (hold_screen(installer->installed.kindle4, &connection->screen)) {
            return "Cannot acquire the Kindle screen";
        }
        if (display_status("Setting up your Kindle",
                           "Preparing your Kindle for gold.",
                           DISPLAY_PREPARE)) {
            return "Cannot display setup progress";
        }
        if (reserve_usb(&connection->usb)) {
            return "Cannot reserve USB during installation";
        }
    }
    if (begin_install(&installer->request)) {
        return "Cannot record installation intent";
    }
    if (installer->pairing == PAIRING_NEW &&
        stage_pairing(&connection->pairing)) {
        fprintf(stderr, "Pairing write: %s\n", strerror(errno));

        return "Cannot save the Oxygen pairing";
    }
    return install_native(installer);
}

static int resume_finished_setup(struct installer *installer) {
    const struct pairing *pair = &installer->connection.pairing;
    int pending = reboot_pending(pair);

    if (pending < 0) {
        return failure("bootstrap", "Invalid setup reboot record");
    }
    if (pending) {
        installer->connection.disposition = CONNECTION_REBOOT;
    }
    return setup_status(installer->device, pair);
}

static int finish_installation(struct installer *installer) {
    cJSON *reply;

    if (installer->pairing != PAIRING_ABSENT) {
        close(installer->install_lock);
        installer->install_lock = -1;
        close_bundle(&installer->bundle);

        return run_connection(&installer->migration, &installer->connection);
    }
    reply = installation_reply(&installer->migration);
    cJSON_AddBoolToObject(reply, "minimal", installer->request.mode.minimal);

    if (installer->installed.kindle4) {
        cJSON *refresh = cJSON_AddObjectToObject(reply, "libraryRefresh");

        cJSON_AddBoolToObject(refresh, "success", refresh_library(true) == 0);
    }
    return print_reply(reply);
}

static int run_installer(struct installer *installer) {
    const char *error;

    switch (installer->action) {
    case SETUP_FINISH:
        return resume_finished_setup(installer);
    case SETUP_CONNECT:
        if (!installer->installed.opkg || !installer->installed.oxide) {
            return failure("bootstrap", "Installed components are unavailable");
        }
        break;
    case SETUP_INSTALL:
        error = prepare_installation(installer);
        if (error) {
            if (installer->connection.screen.manager) {
                display_setup_error(error);
            }
            return failure("bootstrap", error);
        }
        break;
    }
    return finish_installation(installer);
}

static int close_installer(int status, struct installer *installer) {
    status = finish_connection(status, &installer->connection);
    if (installer->install_lock >= 0) {
        close(installer->install_lock);
    }
    if (installer->connection_lock >= 0) {
        close(installer->connection_lock);
    }
    close_bundle(&installer->bundle);
    return status;
}

int bootstrap(const struct device *device,
              const struct install_request *request) {
    struct device target = *device;
    struct installer installer = {
        .device = &target,
        .request = *request,
        .bundle.directory = -1,
        .connection_lock = -1,
        .install_lock = -1,
        .action = SETUP_INSTALL,
    };
    const char *error;
    int status;

    if (require_kindle(device)) {
        return failure("permission", "Installation requires root on a Kindle");
    }
    target.rootless |= request->mode.rootless;
    error = open_installer(request->directory, &installer);

    if (!error) {
        error = inspect_setup(&installer);
    }
    status = error ? failure("bootstrap", error) : run_installer(&installer);
    return close_installer(status, &installer);
}
