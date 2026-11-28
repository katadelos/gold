#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/json.h"
#include "gold.h"
#include "install/bundle.h"

#define DEFAULT_SDK_TIMEOUT 1800
#define MAX_SDK_TIMEOUT 86400

bool relative_path(const char *path) {
    if (!path || !*path || strlen(path) >= PATH_MAX) {
        return false;
    }
    for (;;) {
        size_t component_length = strcspn(path, "/");

        if (!component_length || (component_length == 1 && *path == '.') ||
            (component_length == 2 && !strncmp(path, "..", 2))) {
            return false;
        }
        if (!path[component_length]) {
            return true;
        }
        path += component_length + 1;
    }
}

/* Open each component relative to its parent so links cannot leave the bundle.
 */
int bundle_file(int directory, const char *name) {
    char parts[PATH_MAX];

    if (!relative_path(name)) {
        errno = EINVAL;
        return -1;
    }
    strcpy(parts, name);
    int parent = dup(directory);

    if (parent < 0) {
        return -1;
    }
    char *part = parts;

    for (;;) {
        char *slash = strchr(part, '/');

        if (slash) {
            *slash = 0;
        }
        int child = openat(parent,
                           part,
                           O_RDONLY | O_NONBLOCK | O_NOFOLLOW |
                               (slash ? O_DIRECTORY : 0));

        close(parent);
        if (child < 0 || !slash) {
            return child;
        }
        part = slash + 1;
        parent = child;
    }
}

static bool regular_payload(int directory, const char *name, bool allow_empty) {
    int fd = bundle_file(directory, name);

    if (fd < 0) {
        return false;
    }
    struct stat metadata;
    bool valid = !fstat(fd, &metadata) && S_ISREG(metadata.st_mode) &&
                 (allow_empty || metadata.st_size > 0);

    close(fd);
    return valid;
}

static bool offline_packages(const cJSON *opkg) {
    const char *bundle = json_string(opkg, "bundle");
    const cJSON *packages = cJSON_GetObjectItemCaseSensitive(opkg, "packages");

    if (!bundle || strcmp(bundle, "sdk") || !cJSON_IsArray(packages)) {
        return false;
    }
    const char *const required[] = {"opkg",
                                    "supernet",
                                    "usbnet-autoip",
                                    "udhcpd"};
    bool present[ARRAY_SIZE(required)] = {false};
    const cJSON *package;
    cJSON_ArrayForEach (package, packages) {
        if (!cJSON_IsString(package)) {
            return false;
        }
        for (size_t i = 0; i < ARRAY_SIZE(required); ++i) {
            if (!strcmp(package->valuestring, required[i])) {
                present[i] = true;
            }
        }
    }
    for (size_t i = 0; i < ARRAY_SIZE(required); i++) {
        if (!present[i]) {
            return false;
        }
    }
    return true;
}

static const char *read_payload_file(const cJSON *entry,
                                     const char *destination,
                                     struct payload_file *file) {
    const char *source = json_string(entry, "source");
    double mode = json_number(entry, "mode");

    if (!relative_path(source) || !relative_path(destination)) {
        return "Invalid payload path";
    }
    if (strncmp(destination, "bin/", 4) && strncmp(destination, "lib/", 4) &&
        strncmp(destination, "share/", 6)) {
        return "Invalid payload destination";
    }
    if (mode != 0644 && mode != 0755) {
        return "Invalid payload mode";
    }
    *file = (struct payload_file){
        .source = source,
        .destination = destination,
        .mode = (mode_t)mode,
    };
    return NULL;
}

static int compare_destination(const void *left, const void *right) {
    const struct payload_file *first = left;
    const struct payload_file *second = right;

    return strcmp(first->destination, second->destination);
}

static const char *read_payload(const cJSON *inventory, struct bundle *bundle) {
    static const char oxygen_directory[] = "share/oxygen";
    const size_t oxygen_length = sizeof(oxygen_directory) - 1;
    int count = cJSON_GetArraySize(inventory);

    if (!cJSON_IsArray(inventory) || count < 1) {
        return "Missing payload inventory";
    }

    bundle->files = calloc((size_t)count, sizeof(*bundle->files));

    if (!bundle->files) {
        return "Cannot allocate payload inventory";
    }

    const cJSON *entry;
    cJSON_ArrayForEach (entry, inventory) {
        const char *destination = json_string(entry, "destination");
        const char *error;

        if (!destination) {
            return "Missing payload destination";
        }
        if (bundle->minimal &&
            !strncmp(destination, oxygen_directory, oxygen_length) &&
            (!destination[oxygen_length] ||
             destination[oxygen_length] == '/')) {
            continue;
        }
        error = read_payload_file(entry,
                                  destination,
                                  &bundle->files[bundle->count]);
        if (error) {
            return error;
        }
        bundle->count++;
    }
    qsort(bundle->files,
          bundle->count,
          sizeof(*bundle->files),
          compare_destination);
    for (size_t index = 1; index < bundle->count; index++) {
        if (!strcmp(bundle->files[index - 1].destination,
                    bundle->files[index].destination)) {
            return "Duplicate payload destination";
        }
    }
    return bundle->count ? NULL : "Missing payload inventory";
}

const char *read_manifest(struct bundle *bundle) {
    const cJSON *manifest = bundle->manifest;

    bundle->sdk_timeout = 0;
    if (!bundle->minimal) {
        const cJSON *timeout =
            cJSON_GetObjectItemCaseSensitive(manifest, "sdkTimeoutSeconds");

        bundle->sdk_timeout = DEFAULT_SDK_TIMEOUT;
        if (timeout) {
            double seconds = cJSON_GetNumberValue(timeout);

            if (!(seconds >= 1 && seconds <= MAX_SDK_TIMEOUT) ||
                seconds != (unsigned)seconds) {
                return "Invalid SDK timeout";
            }
            bundle->sdk_timeout = (unsigned)seconds;
        }
    }
    bundle->version = json_string(manifest, "version");
    bundle->platform = json_string(manifest, "platform");
    bundle->integration = json_string(manifest, "integration");
    bundle->minimum_kernel = json_string(manifest, "minimumKernel");

    if (!bundle->version || !bundle->platform || !bundle->integration ||
        !bundle->minimum_kernel) {
        return "Incomplete manifest";
    }

    const cJSON *opkg = cJSON_GetObjectItemCaseSensitive(manifest, "opkg");

    if (!bundle->minimal && !offline_packages(opkg)) {
        return "Incomplete offline SDK package list";
    }
    return read_payload(cJSON_GetObjectItemCaseSensitive(manifest, "files"),
                        bundle);
}

void close_bundle(struct bundle *bundle) {
    free(bundle->files);

    cJSON_Delete(bundle->manifest);
    if (bundle->directory >= 0) {
        close(bundle->directory);
    }
    *bundle = (struct bundle){.directory = -1};
}

static const char *load_bundle(struct bundle *bundle) {
    int descriptor = bundle_file(bundle->directory, "manifest.json");
    const char *error;

    if (descriptor < 0) {
        return "Cannot read manifest";
    }
    bundle->manifest = read_json_fd(descriptor);
    close(descriptor);
    if (!bundle->manifest) {
        return "Cannot read manifest";
    }

    error = read_manifest(bundle);
    if (error) {
        return error;
    }
    for (size_t i = 0; i < bundle->count; i++) {
        if (!regular_payload(bundle->directory,
                             bundle->files[i].source,
                             false)) {
            return "Missing or invalid payload file";
        }
    }
    if (!bundle->minimal &&
        (!regular_payload(bundle->directory, "sdk/install", false) ||
         !regular_payload(bundle->directory, "sdk/bundle.tar.gz", false) ||
         !regular_payload(bundle->directory,
                          "sdk/extra-packages.list",
                          true))) {
        return "Incomplete offline SDK";
    }
    return NULL;
}

const char *open_bundle(const char *path, bool minimal, struct bundle *bundle) {
    const char *error;

    *bundle = (struct bundle){
        .directory = open(path, O_DIRECTORY | O_RDONLY | O_CLOEXEC),
        .minimal = minimal,
    };
    if (bundle->directory < 0) {
        return "Cannot open bundle directory";
    }
    error = load_bundle(bundle);
    if (error) {
        close_bundle(bundle);
    }
    return error;
}
