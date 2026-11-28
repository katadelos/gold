#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "core/files.h"
#include "core/result.h"
#include "gold.h"
#include "install/bundle.h"
#include "install/install.h"
#include "install/migration.h"
#include "install/receipt.h"
#include "platform/device.h"

static bool older_kernel(struct kernel_version running,
                         struct kernel_version minimum) {
    if (running.major != minimum.major) {
        return running.major < minimum.major;
    }
    if (running.minor != minimum.minor) {
        return running.minor < minimum.minor;
    }
    return running.patch < minimum.patch;
}

const char *check_firmware(const struct inspection *info,
                           const struct bundle *bundle) {
    if (!strcmp(info->platform, "unknown") ||
        strcmp(bundle->platform, info->platform)) {
        return "Bundle does not match the firmware ABI";
    }
    if (strcmp(bundle->integration, info->kindle4 ? "kindle4" : "oxide")) {
        return "Unsupported firmware integration";
    }
    if (info->kindle4 && info->rootless) {
        return "Rootless installation is not supported on Kindle 4";
    }
    struct kernel_version running, minimum;

    if (!parse_kernel_version(bundle->minimum_kernel, &minimum) ||
        !parse_kernel_version(info->kernel, &running)) {
        return "Invalid kernel version";
    }
    if (older_kernel(running, minimum)) {
        return "Device kernel is older than the bundle minimum";
    }
    return NULL;
}

int plan(const struct device *device, const struct install_request *request) {
    struct inspection info;
    struct bundle bundle;
    struct migration kmc;
    const char *error;
    cJSON *reply;
    int temporary_boot;

    if (inspect_device(device, &info)) {
        return failure("plan", strerror(errno));
    }
    info.rootless |= request->mode.rootless;
    info.minimal = request->mode.minimal;
    temporary_boot = file_present(device, "/etc/upstart/.kppmods");

    if (temporary_boot < 0) {
        return failure("plan", strerror(errno));
    }
    if (temporary_boot) {
        return failure("plan", "Temporary KPP boot configuration is active");
    }

    error = open_bundle(request->directory, request->mode.minimal, &bundle);

    if (error) {
        return failure("plan", error);
    }

    error = check_firmware(&info, &bundle);
    close_bundle(&bundle);

    if (error) {
        return failure("plan", error);
    }

    if (inspect_migration(device, &info, &kmc)) {
        return failure("plan", "Cannot inspect KMC migration");
    }
    reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "success", true);
    cJSON_AddStringToObject(reply, "platform", info.platform);
    cJSON_AddStringToObject(reply, "kernel", info.kernel);
    cJSON_AddBoolToObject(reply, "rootless", info.rootless);
    cJSON_AddBoolToObject(reply, "minimal", info.minimal);
    cJSON_AddBoolToObject(reply, "crashRecovery", false);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(reply, "migrations"),
                         migration_reply(&kmc));

    return print_reply(reply);
}
