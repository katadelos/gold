#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/files.h"
#include "core/json.h"
#include "core/storage.h"
#include "gold.h"
#include "install/migration.h"
#include "platform/device.h"
#include "platform/firmware.h"
#include "platform/registry.h"

#define RESET_SCRIPT_CAPACITY (256 * 1024)
#define MARKED_FILE_CAPACITY 65536

enum text_marker {
    TEXT_UNMARKED = 0,
    TEXT_KMC_PATH = 1,
    TEXT_KMC_WEBSITE = 2,
};

struct migration_marker {
    const char *path;
    size_t text_capacity;
    bool dispatcher;
};

struct migration_copy {
    const char *installed;
    const char *source;
    bool rootfs;
};

static const char reset_path[] = "/usr/sbin/factory_reset";
static const char reset_prefix[] =
    "#!/bin/sh\n\n"
    "if [ -f /var/local/kmc/sbin/kmc_reset.sh ]; then\n"
    "    sh /var/local/kmc/sbin/kmc_reset.sh\n"
    "fi\n\n";

static const char *const state_names[] = {
    [MIGRATION_NOT_NEEDED] = "not-needed",
    [MIGRATION_PENDING] = "pending",
    [MIGRATION_RUNNING] = "running",
    [MIGRATION_COMPLETE] = "complete",
};

static const char *const search_tables[] = {
    "/app/kpp_app_cmds.json",
    "/usr/share/app/kpp_sys_cmds.json",
    "/usr/share/webkit-1.0/pillow/debug_cmds.json",
};

static const char *migration_state_name(enum migration_state state) {
    return state >= MIGRATION_NOT_NEEDED && state <= MIGRATION_COMPLETE
               ? state_names[state]
               : NULL;
}

static int read_migration_state(const char *name, enum migration_state *state) {
    if (!name) {
        return -1;
    }
    for (size_t i = 0; i < ARRAY_SIZE(state_names); i++) {
        if (!strcmp(name, state_names[i])) {
            *state = (enum migration_state)i;
            return 0;
        }
    }
    return -1;
}

static int read_text_markers(const char *path, size_t capacity) {
    char *text = malloc(capacity);
    int markers = TEXT_UNMARKED;

    if (!text) {
        return -1;
    }
    if (read_text(path, capacity, text)) {
        markers = errno == ENOENT ? TEXT_UNMARKED : -1;
    } else {
        if (strstr(text, "/var/local/kmc/")) {
            markers |= TEXT_KMC_PATH;
        }
        if (strstr(text, "kindlemodding.org")) {
            markers |= TEXT_KMC_WEBSITE;
        }
    }
    free(text);
    return markers;
}

static int inspect_marker(const struct device *device,
                          const struct migration_marker *marker) {
    char path[PATH_MAX];
    int contents;

    if (!marker->text_capacity) {
        return file_present(device, marker->path);
    }
    if (resolve_file(device, marker->path, path)) {
        return errno == ENOENT ? 0 : -1;
    }
    contents = read_text_markers(path, marker->text_capacity);
    return contents < 0 ? -1 : !!(contents & TEXT_KMC_PATH);
}

static bool kmc_command(const char *command, bool dispatcher) {
    return command && (strstr(command, "/var/local/kmc/") ||
                       (dispatcher && !strcmp(command, "/usr/bin/logThis.sh")));
}

/* Scan a private JSON copy; persist its edits only during migration. */
static int scan_search_commands(const struct device *device,
                                bool dispatcher,
                                bool remove_owned) {
    int detected = 0;

    for (size_t i = 0; i < ARRAY_SIZE(search_tables); i++) {
        cJSON *table;
        bool changed = false;
        int found = read_record(device, search_tables[i], &table);
        int status = 0;

        if (found < 0) {
            return -1;
        }
        if (!found) {
            continue;
        }
        for (cJSON *entry = table->child, *next; entry; entry = next) {
            const char *command = cJSON_GetStringValue(entry);

            next = entry->next;
            if (!kmc_command(command, dispatcher)) {
                continue;
            }
            cJSON_Delete(cJSON_DetachItemViaPointer(table, entry));
            changed = true;
        }
        detected |= changed;
        if (changed && remove_owned) {
            status = write_record(search_tables[i], table, 0644);
        }
        cJSON_Delete(table);
        if (status) {
            return -1;
        }
    }
    return detected;
}

cJSON *migration_reply(const struct migration *migration) {
    static const char *const full_steps[] = {"search-commands",
                                             "application-registry",
                                             "owned-files"};
    static const char *const rootless_steps[] = {"application-registry",
                                                 "writable-files"};
    cJSON *reply = cJSON_CreateObject();
    cJSON *steps =
        migration->rootless
            ? cJSON_CreateStringArray(rootless_steps,
                                      ARRAY_SIZE(rootless_steps))
            : cJSON_CreateStringArray(full_steps, ARRAY_SIZE(full_steps));

    if (!cJSON_AddStringToObject(reply, "id", "kmc-to-gold-v1") ||
        !cJSON_AddBoolToObject(reply, "detected", migration->detected) ||
        !cJSON_AddBoolToObject(reply, "recorded", migration->recorded) ||
        !cJSON_AddBoolToObject(reply, "rootless", migration->rootless) ||
        !cJSON_AddStringToObject(reply,
                                 "state",
                                 migration_state_name(migration->state)) ||
        !cJSON_AddItemToObject(reply, "steps", steps)) {
        cJSON_Delete(steps);
        cJSON_Delete(reply);
        return NULL;
    }

    return reply;
}

static int inspect_rootfs_kmc(const struct device *device, bool rootless) {
    static const struct migration_marker markers[] = {
        {"/etc/upstart/kmc.conf", 0, false},
        {"/etc/upstart/kmc.conf.gold-disabled", 0, false},
        {"/usr/sbin/factory_reset", RESET_SCRIPT_CAPACITY, false},
        {"/usr/bin/logThis.sh", RESET_SCRIPT_CAPACITY, true},
    };
    bool dispatcher = false;
    int detected = 0;
    int commands;

    for (size_t i = 0; i < ARRAY_SIZE(markers); i++) {
        int present = inspect_marker(device, &markers[i]);

        if (present < 0) {
            return -1;
        }
        detected |= present;
        dispatcher |= markers[i].dispatcher && present;
    }
    commands = scan_search_commands(device, dispatcher, false);
    if (commands < 0) {
        return -1;
    }
    detected |= commands;
    if (rootless) {
        int extractor =
            file_present(device, "/usr/lib/ccat/sh_integration_extractor.so");

        if (extractor < 0) {
            return -1;
        }
        /* Rootfs hooks must not outlive the writable KMC files they use. */
        if (detected || extractor) {
            errno = EROFS;
            return -1;
        }
    }
    return detected;
}

static int kmc_detected(const struct device *device, bool rootless) {
    int rootfs = inspect_rootfs_kmc(device, rootless);
    int registry, storage;

    if (rootfs < 0) {
        return -1;
    }
    registry = registry_has_kmc(device);
    if (registry < 0) {
        return -1;
    }
    storage = file_present(device, "/var/local/kmc");
    if (storage < 0) {
        return -1;
    }
    return registry || rootfs || storage;
}

int inspect_migration(const struct device *device,
                      const struct inspection *info,
                      struct migration *migration) {
    enum migration_state saved_state = MIGRATION_NOT_NEEDED;
    bool was_detected = false;
    cJSON *journal;
    int detected, found, invalid;

    if (!info->kindle4 && !info->rootless && !strcmp(device->root, "/") &&
        preflight_kmc()) {
        return -1;
    }
    detected = info->kindle4 ? 0 : kmc_detected(device, info->rootless);

    if (detected < 0) {
        return -1;
    }

    found =
        read_record(device, GOLD "/migrations/kmc-to-gold-v1.json", &journal);

    if (found < 0) {
        return -1;
    }

    invalid = found && (json_read_bool(journal, "detected", &was_detected) ||
                        read_migration_state(json_string(journal, "state"),
                                             &saved_state));
    cJSON_Delete(journal);
    if (invalid) {
        errno = EINVAL;
        return -1;
    }
    *migration = (struct migration){
        .state = detected ? MIGRATION_PENDING : saved_state,
        .detected = detected || was_detected,
        .recorded = found,
        .rootless = info->rootless,
    };
    return 0;
}

/* Return one only for the exact KMC hook that Gold can safely remove. */
static int read_reset_hook(char script[RESET_SCRIPT_CAPACITY]) {
    if (read_text(reset_path, RESET_SCRIPT_CAPACITY, script)) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!strncmp(script, reset_prefix, strlen(reset_prefix))) {
        return 1;
    }
    if (strstr(script, "/var/local/kmc/")) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int preflight_kmc(void) {
    char script[RESET_SCRIPT_CAPACITY];

    return read_reset_hook(script) < 0 ? -1 : 0;
}

static int remove_search_commands(void) {
    const struct device device = {.root = "/"};
    int markers =
        read_text_markers("/usr/bin/logThis.sh", MARKED_FILE_CAPACITY);
    bool dispatcher = markers & TEXT_KMC_PATH;

    if (markers < 0 || scan_search_commands(&device, dispatcher, true) < 0) {
        return -1;
    }
    return dispatcher ? remove_file("/usr/bin/logThis.sh") : 0;
}

static int restore_reset(void) {
    char script[RESET_SCRIPT_CAPACITY];
    const char *original = script + strlen(reset_prefix);
    int found = read_reset_hook(script);
    int equal;

    if (found <= 0) {
        return found;
    }
    if (replace_file(reset_path, original, strlen(original), 0755)) {
        return -1;
    }
    equal = files_equal(reset_path, "/usr/sbin/factory_reset.bck");
    if (equal < 0) {
        return -1;
    }
    return equal ? remove_file("/usr/sbin/factory_reset.bck") : 0;
}

static int remove_kmc_links(void) {
    static const char *const links[] = {"/var/local/mkk/gandalf",
                                        "/var/local/mkk/su"};
    bool owned[ARRAY_SIZE(links)] = {false};

    if (make_mutable("/var/local/mkk")) {
        return -1;
    }
    for (size_t i = 0; i < ARRAY_SIZE(links); i++) {
        char target[PATH_MAX];
        ssize_t length = readlink(links[i], target, sizeof(target) - 1);

        if (length < 0) {
            if (errno == ENOENT || errno == EINVAL) {
                continue;
            }
            return -1;
        }
        target[length] = 0;
        owned[i] = !strncmp(target, "/var/local/kmc/", 15) ||
                   !strncmp(target, "../kmc/", 7);

        if (i == 1 && owned[0] &&
            (!strcmp(target, "gandalf") ||
             !strcmp(target, "/var/local/mkk/gandalf"))) {
            owned[i] = true;
        }
    }
    /* Remove the dependent alias first. A retry must still be able to
     * identify its KMC target after interruption. */
    for (size_t i = ARRAY_SIZE(links); i > 0; i--) {
        if (owned[i - 1] && remove_file(links[i - 1])) {
            return -1;
        }
    }
    return 0;
}

static int remove_identified_copies(bool rootless) {
    static const struct migration_copy copies[] = {
        {"/usr/lib/ccat/sh_integration_extractor.so",
         "/var/local/kmc/lib/sh_integration_extractor.so",
         true},
        {"/mnt/us/libkh/bin/fbink", "/var/local/kmc/bin/fbink", false},
        {"/mnt/us/libkh/bin/fbink",
         "/var/local/kmc/kindlepw2/bin/fbink",
         false},
        {"/mnt/us/libkh/bin/fbink", "/var/local/kmc/kindlehf/bin/fbink", false},
        {"/mnt/us/libkh/bin/fbink", "/var/local/kmc/armel/bin/fbink", false},
        {"/mnt/us/libkh/bin/fbink", "/var/local/kmc/armhf/bin/fbink", false},
    };

    static const char *const marked[] = {"/var/local/mkk/dispatch.sh",
                                         "/mnt/us/documents/run_bridge.sh",
                                         "/var/local/jailbreak.txt",
                                         "/mnt/us/documents/JAILBROKEN.txt"};

    for (size_t i = 0; i < ARRAY_SIZE(copies); i++) {
        if (rootless && copies[i].rootfs) {
            continue;
        }
        int equal = files_equal(copies[i].source, copies[i].installed);

        if (equal < 0 || (equal && remove_file(copies[i].installed))) {
            return -1;
        }
    }
    for (size_t i = 0; i < ARRAY_SIZE(marked); i++) {
        int markers = read_text_markers(marked[i], MARKED_FILE_CAPACITY);

        if (markers < 0 || (markers && remove_file(marked[i]))) {
            return -1;
        }
    }
    return 0;
}

static int remove_kmc_books(void) {
    DIR *directory = opendir("/mnt/us/documents");
    int status = -1;

    if (!directory) {
        return -1;
    }
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(directory);

        if (!entry) {
            status = errno ? -1 : 0;
            break;
        }
        const char *suffix = strrchr(entry->d_name, '.');

        if (!suffix || (strcmp(suffix, ".run_hotfix") &&
                        strcmp(suffix, ".run_emergency"))) {
            continue;
        }
        char path[PATH_MAX];
        struct stat metadata;

        if (join_path("/mnt/us/documents", entry->d_name, path) ||
            lstat(path, &metadata)) {
            break;
        }
        if ((S_ISREG(metadata.st_mode) || S_ISLNK(metadata.st_mode)) &&
            remove_file(path)) {
            break;
        }
    }
    closedir(directory);

    return status;
}

static int remove_kpm_package(void) {
    const struct device device = {.root = "/"};
    cJSON *manifest;
    int found = read_record(&device,
                            "/mnt/us/kmc/kpm/packages/kpm/manifest.json",
                            &manifest);
    const char *id;
    bool owned;

    if (found <= 0) {
        return found;
    }
    id = json_string(manifest, "id");
    owned = id && !strcmp(id, "kpm");
    cJSON_Delete(manifest);
    return owned ? remove_tree("/mnt/us/kmc/kpm/packages/kpm") : 0;
}

static int prune_kmc_directories(void) {
    static const char *const directories[] = {
        "/mnt/us/kmc/kpm/packages",
        "/mnt/us/kmc/kpm",
        "/mnt/us/kmc",
        "/mnt/us/libkh/bin",
        "/mnt/us/libkh",
        "/var/local/mkk",
    };

    for (size_t i = 0; i < ARRAY_SIZE(directories); i++) {
        if (rmdir(directories[i]) && errno != ENOENT && errno != ENOTEMPTY &&
            errno != EEXIST) {
            return -1;
        }
    }
    return 0;
}

static int remove_kmc_files(bool rootless) {
    static const char *const owned[] = {
        "/var/local/kmc",
        "/mnt/us/jb.sh.debug",
        "/mnt/us/jb.sh.runmode0",
        "/mnt/us/jb.sh.runmode1",
        "/mnt/us/jb.sh.runmode2",
        "/mnt/us/jb.sh.log",
        "/mnt/us/documents/kmc_log",
        "/mnt/us/documents/kmc_log.tar.gz",
        "/mnt/us/kmc/kpm/cache",
        "/mnt/us/kmc/kpm/tmp",
        "/mnt/us/kmc/kpm/packages/tmp",
    };

    /* Keep the job definition available until Upstart has stopped it. */
    if (!rootless && (stop_job("kmc") ||
                      remove_file("/etc/upstart/kmc.conf") ||
                      remove_file("/etc/upstart/kmc.conf.gold-disabled") ||
                      restore_reset())) {
        return -1;
    }
    if (remove_kmc_links() || remove_identified_copies(rootless) ||
        remove_kmc_books()) {
        return -1;
    }
    /* Identify copies and links before removing their source tree. */
    for (size_t i = 0; i < ARRAY_SIZE(owned); i++) {
        if (remove_tree(owned[i])) {
            return -1;
        }
    }
    if (remove_kpm_package()) {
        return -1;
    }
    return prune_kmc_directories();
}

static int save_migration(const struct migration *migration) {
    cJSON *record = migration_reply(migration);
    int status;

    if (!record) {
        return -1;
    }
    status = write_record(GOLD "/migrations/kmc-to-gold-v1.json", record, 0600);

    cJSON_Delete(record);
    return status;
}

bool migration_required(const struct migration *migration) {
    return migration->state == MIGRATION_PENDING ||
           migration->state == MIGRATION_RUNNING;
}

int migrate_kmc(struct migration *migration) {
    const struct device device = {.root = "/"};
    int preflight;

    if (!migration_required(migration)) {
        return 0;
    }
    preflight = migration->rootless ? inspect_rootfs_kmc(&device, true)
                                    : preflight_kmc();
    if (preflight < 0 || make_directory(GOLD "/migrations", 0700)) {
        return -1;
    }
    migration->state = MIGRATION_RUNNING;
    migration->recorded = true;

    if (save_migration(migration)) {
        return -1;
    }
    if ((!migration->rootless && remove_search_commands()) ||
        remove_kmc_registry() || remove_kmc_files(migration->rootless)) {
        return -1;
    }
    migration->state = MIGRATION_COMPLETE;

    return save_migration(migration);
}
