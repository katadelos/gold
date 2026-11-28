#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/files.h"
#include "core/json.h"
#include "gold.h"
#include "install/receipt.h"
#include "platform/device.h"

enum {
    ELF32_HEADER_SIZE = 52,
    ELF_MACHINE_OFFSET = 18,
    ELF_ARM_MACHINE = 40,
    ELF_ARM_FLOAT_ABI_OFFSET = 37,
    ELF_ARM_HARD_FLOAT = 4,
    DEVICE_PROTOCOL_VERSION = 2,
};

bool parse_kernel_version(const char *text, struct kernel_version *version) {
    return sscanf(text,
                  "%u.%u.%u",
                  &version->major,
                  &version->minor,
                  &version->patch) == 3;
}

static int optional_text(const struct device *device,
                         const char *name,
                         char *buffer,
                         size_t capacity) {
    char path[PATH_MAX];

    if (resolve_file(device, name, path)) {
        return errno == ENOENT ? 0 : -1;
    }
    return read_text(path, capacity, buffer) ? -1 : 1;
}

static const char *detect_platform(const struct device *device,
                                   const char *kernel) {
    static const char signature[] = "\177ELF\1\1";
    struct kernel_version version;
    unsigned char header[ELF32_HEADER_SIZE];
    char path[PATH_MAX];
    FILE *shell;
    size_t bytes_read;

    if (!parse_kernel_version(kernel, &version) ||
        (version.major < 3 && !(version.major == 2 && version.minor == 6))) {
        return "unknown";
    }
    if (resolve_file(device, "/bin/sh", path)) {
        return "unknown";
    }
    shell = fopen(path, "rb");
    if (!shell) {
        return "unknown";
    }
    bytes_read = fread(header, 1, sizeof(header), shell);
    fclose(shell);
    if (bytes_read != sizeof(header) ||
        memcmp(header, signature, sizeof(signature) - 1) ||
        header[ELF_MACHINE_OFFSET] != ELF_ARM_MACHINE ||
        header[ELF_MACHINE_OFFSET + 1]) {
        return "unknown";
    }
    if (header[ELF_ARM_FLOAT_ABI_OFFSET] & ELF_ARM_HARD_FLOAT) {
        return "kindlehf";
    }
    return version.major == 2 ? "kindle5" : "kindlepw2";
}

static int read_firmware(const struct device *device, struct inspection *info) {
    static const char *const version_paths[] = {
        "/etc/prettyversion.txt",
        "/mnt/us/system/version.txt",
    };

    for (size_t i = 0; i < ARRAY_SIZE(version_paths); i++) {
        int found = optional_text(device,
                                  version_paths[i],
                                  info->firmware,
                                  sizeof(info->firmware));

        if (found) {
            return found < 0 ? -1 : 0;
        }
    }
    strcpy(info->firmware, "unknown");
    return 0;
}

static int read_oxide_version(const struct device *device,
                              struct inspection *info) {
    cJSON *manifest;
    int found = read_record(device, GOLD "/manifest.json", &manifest);
    int status = 0;

    if (found <= 0) {
        return found;
    }
    if (cJSON_GetObjectItemCaseSensitive(manifest, "oxideVersion")) {
        status = json_read_string(manifest,
                                  "oxideVersion",
                                  sizeof(info->oxide_version),
                                  info->oxide_version);
    }
    cJSON_Delete(manifest);
    return status;
}

static int inspect_component(const struct device *device,
                             const char *path,
                             bool *installed) {
    int present = file_present(device, path);

    if (present < 0) {
        return -1;
    }
    *installed = present;
    return 0;
}

static int mapped_root_entry(const struct device *device, const char *line) {
    unsigned major, minor;
    char target[4096];
    char path[PATH_MAX];
    const char *separator, *source;

    if (sscanf(line, "%*u %*u %u:%u %*s %4095s", &major, &minor, target) != 3 ||
        strcmp(target, "/")) {
        return 0;
    }
    separator = strstr(line, " - ");
    source = separator ? strchr(separator + 3, ' ') : NULL;
    if (source && (!strncmp(source + 1, "/dev/dm-", 8) ||
                   !strncmp(source + 1, "/dev/mapper/", 12))) {
        return 1;
    }
    /* The source can be /dev/root; the kernel device number still
     * identifies the actual mapped root. */
    snprintf(path, sizeof(path), "/sys/dev/block/%u:%u/dm", major, minor);
    return file_present(device, path);
}

static int root_is_device_mapper(const struct device *device) {
    char *line = NULL;
    char path[PATH_MAX];
    size_t capacity = 0;
    int mapped = 0;

    if (resolve_file(device, "/proc/self/mountinfo", path)) {
        return errno == ENOENT ? 0 : -1;
    }
    FILE *mounts = fopen(path, "r");

    if (!mounts) {
        return -1;
    }
    while (!mapped && getline(&line, &capacity, mounts) >= 0) {
        mapped = mapped_root_entry(device, line);
    }
    if (ferror(mounts)) {
        mapped = -1;
    }
    free(line);
    fclose(mounts);
    return mapped;
}

int inspect_device(const struct device *device, struct inspection *info) {
    char command_line[16384] = "";
    const char *oxide_path, *firmware;
    struct installation_mode mode;

    *info = (struct inspection){0};
    if (read_firmware(device, info) ||
        optional_text(device,
                      "/proc/sys/kernel/osrelease",
                      info->kernel,
                      sizeof(info->kernel)) < 0 ||
        optional_text(device,
                      "/proc/cmdline",
                      command_line,
                      sizeof(command_line)) < 0) {
        return -1;
    }
    firmware = info->firmware;
    if (!strncmp(firmware, "Kindle ", 7)) {
        firmware += 7;
    }
    info->kindle4 = !strncmp(firmware, "4.", 2);
    info->kernel[strcspn(info->kernel, "\r\n")] = 0;
    info->platform = detect_platform(device, info->kernel);
    int mapped_root = root_is_device_mapper(device);

    if (mapped_root < 0 || read_install_mode(device, &mode)) {
        return -1;
    }
    info->verified_root = mapped_root || strstr(command_line, "verity") ||
                          strstr(command_line, "dm-mod.create=");
    info->rootless = mode.rootless || device->rootless || info->verified_root;
    info->minimal = mode.minimal;
    oxide_path =
        info->kindle4 ? "/opt/amazon/ebook/lib/oxide.jar" : GOLD "/bin/oxide";
    if (inspect_component(device, SDK "/usr/bin/opkg", &info->opkg) ||
        inspect_component(device, oxide_path, &info->oxide)) {
        return -1;
    }
    return read_oxide_version(device, info);
}

static void add_storage_capacity(cJSON *reply, const struct device *device) {
    static const char *const mounts[] = {"/mnt/us", "/var/local"};
    cJSON *storage = cJSON_AddObjectToObject(reply, "storage");

    for (size_t i = 0; i < ARRAY_SIZE(mounts); i++) {
        char path[PATH_MAX];
        struct statvfs filesystem;

        if (!resolve_file(device, mounts[i], path) &&
            !statvfs(path, &filesystem)) {
            cJSON_AddNumberToObject(storage,
                                    mounts[i],
                                    (double)filesystem.f_bavail *
                                        filesystem.f_frsize);
        }
    }
}

cJSON *device_reply(const struct device *device,
                    const struct inspection *info) {
    struct utsname kernel;
    bool live = !strcmp(device->root, "/");
    cJSON *reply = cJSON_CreateObject();

    cJSON_AddBoolToObject(reply, "success", true);
    cJSON_AddStringToObject(reply, "version", GOLD_VERSION);
    if (*info->oxide_version) {
        cJSON_AddStringToObject(reply, "oxideVersion", info->oxide_version);
    }
    cJSON_AddNumberToObject(reply, "protocol", DEVICE_PROTOCOL_VERSION);
    cJSON_AddBoolToObject(reply, "live", live);
    cJSON_AddBoolToObject(reply, "root", geteuid() == 0);
    cJSON_AddStringToObject(reply, "platform", info->platform);
    cJSON_AddStringToObject(reply, "firmware", info->firmware);
    if (live && !uname(&kernel)) {
        cJSON_AddStringToObject(reply, "kernel", kernel.release);
    }
    cJSON_AddBoolToObject(reply, "verifiedRoot", info->verified_root);
    cJSON_AddBoolToObject(reply, "rootless", info->rootless);
    cJSON_AddBoolToObject(reply, "minimal", info->minimal);
    cJSON_AddBoolToObject(reply, "opkgInstalled", info->opkg);
    cJSON_AddBoolToObject(reply, "scriptletsInstalled", info->oxide);
    add_storage_capacity(reply, device);
    return reply;
}

int require_kindle(const struct device *device) {
#ifdef __linux__
    if (!strcmp(device->root, "/") && !geteuid() &&
        (!access("/etc/lab126_version", F_OK) ||
         !access("/etc/prettyversion.txt", F_OK))) {
        return 0;
    }
#else
    (void)device;
#endif
    errno = EPERM;
    return -1;
}

int mounted_userstore(void) {
    FILE *mounts = fopen("/proc/self/mounts", "r");
    char *line = NULL;
    size_t capacity = 0;
    int found = 0;

    if (!mounts) {
        return -1;
    }
    while (getline(&line, &capacity, mounts) >= 0) {
        char target[4096];

        if (sscanf(line, "%*s %4095s", target) == 1 &&
            !strcmp(target, "/mnt/us")) {
            found = 1;
            break;
        }
    }
    if (!found && !feof(mounts)) {
        found = -1;
    }
    free(line);
    fclose(mounts);
    return found;
}
