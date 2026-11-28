#include <errno.h>
#include <string.h>

#include "cJSON.h"
#include "core/files.h"
#include "core/json.h"
#include "core/storage.h"
#include "gold.h"
#include "install/bundle.h"
#include "install/receipt.h"
#include "platform/device.h"

static int read_mode(const cJSON *record, struct installation_mode *mode) {
    const cJSON *rootless =
        cJSON_GetObjectItemCaseSensitive(record, "rootless");
    const cJSON *minimal = cJSON_GetObjectItemCaseSensitive(record, "minimal");

    if ((rootless && !cJSON_IsBool(rootless)) ||
        (minimal && !cJSON_IsBool(minimal))) {
        errno = EINVAL;
        return -1;
    }
    *mode = (struct installation_mode){
        .rootless = cJSON_IsTrue(rootless),
        .minimal = cJSON_IsTrue(minimal),
    };
    return 0;
}

/* Complete and release the record, including when allocation or writing fails.
 */
static int write_install_record(const char *path,
                                const struct installation_mode *mode,
                                cJSON *record) {
    int status = -1;

    if (cJSON_AddBoolToObject(record, "rootless", mode->rootless) &&
        cJSON_AddBoolToObject(record, "minimal", mode->minimal)) {
        status = write_record(path, record, 0600);
    }
    cJSON_Delete(record);
    return status;
}

int read_install_mode(const struct device *device,
                      struct installation_mode *mode) {
    static const char *const paths[] = {GOLD "/install.json",
                                        GOLD "/installing"};

    *mode = (struct installation_mode){0};
    for (size_t index = 0; index < ARRAY_SIZE(paths); index++) {
        cJSON *record;
        struct installation_mode saved;
        int found = read_record(device, paths[index], &record);

        if (found < 0) {
            return -1;
        }
        if (!found) {
            continue;
        }
        int status = read_mode(record, &saved);

        cJSON_Delete(record);
        if (status) {
            return -1;
        }
        mode->rootless |= saved.rootless;
        mode->minimal = saved.minimal;
    }
    return 0;
}

int receipt_present(const struct device *device) {
    int pending = file_present(device, GOLD "/installing");

    if (pending != 0) {
        return pending < 0 ? -1 : 0;
    }
    cJSON *receipt;
    int found = read_record(device, GOLD "/install.json", &receipt);

    if (found <= 0) {
        return found;
    }
    bool valid =
        cJSON_IsString(cJSON_GetObjectItemCaseSensitive(receipt, "version"));

    cJSON_Delete(receipt);
    if (!valid) {
        errno = EINVAL;
    }
    return valid ? 1 : -1;
}

int begin_install(const struct install_request *request) {
    cJSON *record = cJSON_CreateObject();

    if (!cJSON_AddStringToObject(record, "bundle", request->directory) ||
        !cJSON_AddBoolToObject(record, "migration", request->migration)) {
        cJSON_Delete(record);
        return -1;
    }
    return write_install_record(GOLD "/installing", &request->mode, record);
}

int publish_receipt(const struct bundle *bundle,
                    const struct installation_mode *mode) {
    cJSON *receipt = cJSON_CreateObject();

    if (!cJSON_AddStringToObject(receipt, "version", bundle->version) ||
        !cJSON_AddStringToObject(receipt, "integration", bundle->integration)) {
        cJSON_Delete(receipt);
        return -1;
    }
    if (write_install_record(GOLD "/install.json", mode, receipt)) {
        return -1;
    }
    return remove_file(GOLD "/installing");
}

int read_install_request(const struct device *device,
                         struct install_request *request) {
    cJSON *record;

    if (read_record(device, GOLD "/installing", &record) != 1) {
        return -1;
    }
    int status = json_read_string(record,
                                  "bundle",
                                  sizeof(request->directory),
                                  request->directory);

    if (!status && request->directory[0] != '/') {
        status = -1;
    }
    if (!status) {
        status = json_read_bool(record, "migration", &request->migration) ||
                 read_mode(record, &request->mode);
    }
    cJSON_Delete(record);
    return status;
}
