#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/json.h"
#include "core/result.h"
#include "core/storage.h"
#include "gold.h"
#include "install/bundle.h"
#include "install/receipt.h"
#include "oxygen/pairing.h"
#include "oxygen/setup.h"
#include "platform/device.h"
#include "platform/runtime.h"

enum {
    BOOTSTRAP_LOG_LIMIT = 4 * 1024 * 1024
};

int setup_status(const struct device *device, const struct pairing *pairing) {
    struct inspection inspection;

    if (inspect_device(device, &inspection)) {
        return failure("setup-status", strerror(errno));
    }
    int receipt = receipt_present(device);

    if (receipt < 0) {
        return failure("setup-status", strerror(errno));
    }
    cJSON *reply = cJSON_CreateObject();

    cJSON_AddBoolToObject(reply, "success", true);
    cJSON_AddStringToObject(reply, "session", pairing->session);
    cJSON_AddBoolToObject(reply, "finished", pairing->finished);
    cJSON_AddBoolToObject(reply, "management", pairing->finished);
    cJSON_AddBoolToObject(reply,
                          "installed",
                          receipt && !inspection.minimal && inspection.opkg &&
                              inspection.oxide);
    cJSON_AddItemToObject(reply, "device", device_reply(device, &inspection));
    return print_reply(reply);
}

static bool cleanup_path(const char *path) {
    return relative_path(path) && path[0] != '.' && strcmp(path, "documents") &&
           strcmp(path, "gold") && strcmp(path, "supernet") &&
           strncmp(path, "supernet/", 9);
}

static int remove_staged(const char *relative) {
    char path[PATH_MAX], sidecar[PATH_MAX];
    static const char document_prefix[] = "documents/";
    static const char ebook_suffix[] = ".azw3";
    const char *suffixes[] =
        {".sdr", ".mbp", ".mbs", ".apnx", ".phl", ".ea", ".han"};

    if (join_path("/mnt/us", relative, path) || remove_tree(path)) {
        return -1;
    }
    const char *name = strrchr(path, '/') + 1;
    int written = snprintf(sidecar,
                           sizeof(sidecar),
                           "%.*s._%s",
                           (int)(name - path),
                           path,
                           name);

    if (written < 0 || (size_t)written >= sizeof(sidecar) ||
        remove_tree(sidecar)) {
        return -1;
    }
    size_t length = strlen(path);
    size_t suffix_length = sizeof(ebook_suffix) - 1;

    if (strncmp(relative, document_prefix, sizeof(document_prefix) - 1) ||
        length < suffix_length ||
        strcmp(path + length - suffix_length, ebook_suffix)) {
        return 0;
    }
    for (size_t i = 0; i < ARRAY_SIZE(suffixes); i++) {
        written = snprintf(sidecar,
                           sizeof(sidecar),
                           "%.*s%s",
                           (int)(length - suffix_length),
                           path,
                           suffixes[i]);
        if (written < 0 || (size_t)written >= sizeof(sidecar) ||
            remove_tree(sidecar)) {
            return -1;
        }
    }
    return 0;
}

static int cleanup_setup(void) {
    const struct device device = {.root = "/"};
    cJSON *manifest;
    int status = -1;

    if (mounted_userstore() != 1 ||
        read_record(&device, GOLD "/manifest.json", &manifest) != 1) {
        return -1;
    }
    const cJSON *paths = cJSON_GetObjectItemCaseSensitive(manifest, "cleanup");

    if (!cJSON_IsArray(paths) || !paths->child) {
        goto free_manifest;
    }
    const cJSON *entry;

    cJSON_ArrayForEach (entry, paths) {
        if (!cJSON_IsString(entry) || !cleanup_path(entry->valuestring)) {
            goto free_manifest;
        }
    }
    struct stat log;

    if (!lstat("/mnt/us/gold/bootstrap.log", &log)) {
        if (!S_ISREG(log.st_mode) || log.st_size > BOOTSTRAP_LOG_LIMIT ||
            copy_file("/mnt/us/gold/bootstrap.log",
                      GOLD "/bootstrap.log",
                      0600)) {
            goto free_manifest;
        }
    } else if (errno != ENOENT) {
        goto free_manifest;
    }
    cJSON_ArrayForEach (entry, paths) {
        if (remove_staged(entry->valuestring)) {
            goto free_manifest;
        }
    }
    if (remove_tree("/mnt/us/gold") || remove_tree("/mnt/us/._gold")) {
        goto free_manifest;
    }
    status = 0;
free_manifest:
    cJSON_Delete(manifest);
    return status;
}

int reboot_pending(const struct pairing *pairing) {
    const struct device device = {.root = "/"};
    cJSON *record;
    char boot[64];
    int found = read_record(&device, GOLD "/setup-reboot.json", &record);

    if (found <= 0) {
        return found;
    }
    const char *session = json_string(record, "session");
    const char *saved_boot = json_string(record, "boot");
    int status;

    if (!session || !saved_boot || read_boot_id(boot)) {
        status = -1;
    } else if (strcmp(session, pairing->session)) {
        status = 0;
    } else if (strcmp(saved_boot, boot)) {
        status = remove_file(GOLD "/setup-reboot.json");
    } else {
        status = 1;
    }
    cJSON_Delete(record);
    return status;
}

int finish_setup(struct pairing *pairing) {
    char boot[64];
    int status = -1;

    if (pairing->finished) {
        return 0;
    }
    if (publish_pairing(pairing) || cleanup_setup() || read_boot_id(boot)) {
        return -1;
    }
    cJSON *record = cJSON_CreateObject();

    /* Publish the reboot record before removing pending setup. A later boot
     * consumes this record without requesting another reboot. */
    if (cJSON_AddStringToObject(record, "session", pairing->session) &&
        cJSON_AddStringToObject(record, "boot", boot)) {
        status = write_record(GOLD "/setup-reboot.json", record, 0600);
    }
    cJSON_Delete(record);
    if (status || remove_file(GOLD "/setup-pending.json")) {
        return -1;
    }
    pairing->finished = true;
    return 0;
}
