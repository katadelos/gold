#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/json.h"
#include "core/process.h"
#include "core/result.h"
#include "core/storage.h"
#include "gold.h"
#include "install/bundle.h"
#include "install/install.h"
#include "install/receipt.h"
#include "platform/device.h"
#include "platform/firmware.h"
#include "platform/integration.h"
#include "platform/runtime.h"

static int resume_install(const struct device *device) {
    struct install_request request;

    if (read_install_request(device, &request)) {
        return failure(
            "repair",
            "Invalid interrupted installation record; rerun bootstrap");
    }
    return bootstrap(device, &request);
}

static const char *repair_installation(const struct device *device,
                                       struct bundle *bundle,
                                       struct inspection *info) {
    struct root_mount root;
    struct integration_config config;
    const char *error;

    if (inspect_device(device, info) ||
        read_record(device, GOLD "/manifest.json", &bundle->manifest) != 1) {
        return "Cannot read installed firmware metadata";
    }
    bundle->minimal = info->minimal;
    error = read_manifest(bundle);

    if (error) {
        return error;
    }
    error = check_firmware(info, bundle);

    if (error) {
        return error;
    }
    if (restore_payload(bundle)) {
        return "Cannot restore payload permissions";
    }
    config = (struct integration_config){
        .mode = {.rootless = info->rootless, .minimal = info->minimal},
        .kindle4 = info->kindle4,
    };
    if (open_firmware(config.mode.rootless, &root)) {
        return "Cannot remount firmware writable";
    }
    error = configure_integration(&config, false);
    if (!error && !config.mode.rootless && install_reset_hook()) {
        error = "Cannot restore factory reset cleanup";
    }
    error = finish_firmware(error, &root);
    if (error) {
        return error;
    }
    return start_oxide(config.kindle4, false) ? "Cannot start Oxide" : NULL;
}

static const char *activate_runtime(const struct bundle *bundle,
                                    const struct inspection *info,
                                    bool *deferred) {
    char *activate_sdk[] = {"/bin/sh", SDK "/control/activate", NULL};
    int mounted = mounted_userstore();

    /* Firmware repair also runs while USB exports user storage. Executable
     * storage and the optional SDK are restored once it returns. */
    if (mounted < 0) {
        return "Cannot recheck user storage";
    }
    *deferred = !mounted;
    if (*deferred) {
        return NULL;
    }
    if (enable_userstore_exec()) {
        return "Cannot enable executable user storage";
    }
    if (!info->minimal && info->opkg &&
        run_program_timeout(activate_sdk, bundle->sdk_timeout, 0, NULL)) {
        return "SDK activation failed";
    }
    return NULL;
}

static int repair_reply(bool minimal, bool deferred) {
    cJSON *reply = cJSON_CreateObject();

    cJSON_AddBoolToObject(reply, "success", true);
    cJSON_AddBoolToObject(reply, "minimal", minimal);

    if (deferred) {
        cJSON_AddBoolToObject(reply, "runtimeDeferred", true);
    }
    return print_reply(reply);
}

int repair_runtime(const struct device *device, bool *deferred) {
    struct bundle bundle = {.directory = -1};
    struct inspection info;
    const char *error;
    int mounted, receipt, lock, status;

    *deferred = false;
    if (require_kindle(device)) {
        return failure("permission", "Repair requires root on a Kindle");
    }
    mounted = mounted_userstore();

    if (mounted < 0) {
        return failure("repair", "Cannot inspect user storage");
    }
    receipt = receipt_present(device);

    if (receipt < 0) {
        return failure("repair", "Invalid installation receipt");
    }
    if (!receipt) {
        *deferred = !mounted;
        return mounted
                   ? resume_install(device)
                   : puts("{\"success\":true,\"runtimeDeferred\":true}") == EOF;
    }
    lock = lock_operation(GOLD "/bootstrap.lock");

    if (lock < 0) {
        return failure("repair", "Another installer is running");
    }
    error = repair_installation(device, &bundle, &info);
    if (!error) {
        error = activate_runtime(&bundle, &info, deferred);
    }
    status = error ? failure("repair", error)
                   : repair_reply(info.minimal, *deferred);
    close_bundle(&bundle);

    close(lock);
    return status;
}
