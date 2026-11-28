#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/mount.h>
#endif

#include "core/files.h"
#include "core/process.h"
#include "core/storage.h"
#include "gold.h"
#include "platform/assets.h"
#include "platform/device.h"
#include "platform/firmware.h"

enum {
    UPDATE_KEY_MAX_BYTES = 16 * 1024
};

struct updater {
    const char *binary;
    const char *backup;
    const char *disabled;
};

static const struct updater updaters[] = {
    {"/usr/bin/otaupd", "/usr/bin/otaupd.bck", "/usr/bin/otaupd.gold-disabled"},
    {"/usr/bin/otav3", "/usr/bin/otav3.bck", "/usr/bin/otav3.gold-disabled"},
};

int open_firmware(bool rootless, struct root_mount *root) {
    struct statvfs filesystem;

    *root = (struct root_mount){0};
    if (rootless) {
        return 0;
    }
    if (statvfs("/", &filesystem)) {
        return -1;
    }
    root->readonly = (filesystem.f_flag & ST_RDONLY) != 0;
#ifdef __linux__
    if (root->readonly && mount(NULL, "/", NULL, MS_REMOUNT, NULL)) {
        return -1;
    }
#endif
    return 0;
}

int close_firmware(struct root_mount *root) {
#ifdef __linux__
    if (root->readonly &&
        mount(NULL, "/", NULL, MS_REMOUNT | MS_RDONLY, NULL)) {
        return -1;
    }
#endif
    root->readonly = false;
    return 0;
}

const char *finish_firmware(const char *error, struct root_mount *root) {
    int status = close_firmware(root);

    return status && !error ? "Cannot restore firmware mount mode" : error;
}

int stop_job(const char *name) {
    char status[1024];
    char *query[] = {"/sbin/initctl", "status", (char *)name, NULL};
    char *stop[] = {"/sbin/initctl", "stop", (char *)name, NULL};
    const char *current_job = getenv("UPSTART_JOB");

    /* An emergency script can invoke us from this job's pre-start. */
    if (current_job && !strcmp(current_job, name)) {
        return 0;
    }
    if (access("/sbin/initctl", X_OK)) {
        return errno == ENOENT ? 0 : -1;
    }
    if (run_program(query, sizeof(status), status) ||
        !strstr(status, "start/running")) {
        return 0;
    }
    return run_program(stop, 0, NULL);
}

static int disable_updater(const struct updater *updater) {
    const char *source = updater->binary;
    int present = path_present(source);

    if (!present) {
        source = updater->backup;
        present = path_present(source);
    }
    if (present <= 0) {
        return present;
    }
    if (make_mutable(source) || make_mutable(updater->disabled)) {
        return -1;
    }
    return rename(source, updater->disabled);
}

static int block_updates(void) {
    static const char *const jobs[] = {"ota-update", "otaupd", "otav3"};

    for (size_t i = 0; i < ARRAY_SIZE(jobs); i++) {
        if (stop_job(jobs[i])) {
            return -1;
        }
    }
    for (size_t i = 0; i < ARRAY_SIZE(updaters); i++) {
        if (disable_updater(&updaters[i])) {
            return -1;
        }
    }
    return 0;
}

static int restore_updater(const struct updater *updater) {
    int present = path_present(updater->disabled);

    if (present <= 0) {
        return present;
    }
    present = path_present(updater->binary);
    if (present) {
        /* Keep a newer stock binary supplied by a firmware update. */
        return present > 0 ? remove_file(updater->disabled) : -1;
    }
    if (make_mutable(updater->disabled)) {
        return -1;
    }
    return rename(updater->disabled, updater->binary);
}

int restore_updates(void) {
    for (size_t i = 0; i < ARRAY_SIZE(updaters); i++) {
        if (restore_updater(&updaters[i])) {
            return -1;
        }
    }
    return 0;
}

static int copy_update_key(const char *name) {
    char source[PATH_MAX];
    char target[PATH_MAX];
    struct stat metadata;

    if (join_path("/etc/uks", name, source) ||
        join_path(GOLD "/uks", name, target)) {
        return -1;
    }
    if (lstat(source, &metadata) || !S_ISREG(metadata.st_mode) ||
        metadata.st_size <= 0 || metadata.st_size > UPDATE_KEY_MAX_BYTES) {
        return -1;
    }
    if (!strcmp(name, "pubdevkey01.pem")) {
        char key[UPDATE_KEY_MAX_BYTES + 1];

        if (read_text(source, sizeof(key), key) ||
            strcmp(key, development_key)) {
            return -1;
        }
    }
    return copy_file(source, target, 0644);
}

static int copy_update_keys(void) {
    DIR *keys;
    struct dirent *entry;
    size_t copied = 0;
    int status = -1;

    if (remove_tree(GOLD "/uks") || make_directory(GOLD "/uks", 0755)) {
        return -1;
    }
    keys = opendir("/etc/uks");
    if (!keys) {
        return -1;
    }
    for (;;) {
        errno = 0;
        entry = readdir(keys);
        if (!entry) {
            status = !errno && copied ? 0 : -1;
            break;
        }
        if (entry->d_name[0] == '.') {
            continue;
        }
        if (copy_update_key(entry->d_name)) {
            break;
        }
        copied++;
    }
    closedir(keys);
    return status;
}

static int mount_update_keys(void) {
#ifdef __linux__
    if (mount(GOLD "/uks", "/etc/uks", NULL, MS_BIND, NULL)) {
        return -1;
    }
    if (mount(NULL,
              "/etc/uks",
              NULL,
              MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NODEV | MS_NOSUID |
                  MS_NOEXEC,
              NULL)) {
        umount("/etc/uks");
        return -1;
    }
#endif
    return 0;
}

static int install_update_key(void) {
    struct statvfs filesystem;
    struct stat stock, shadow;
    const char *directory = "/etc/uks";
    char key[PATH_MAX];
    bool bind_required = false;

    if (make_directory(directory, 0755) || statvfs(directory, &filesystem)) {
        return -1;
    }
    /* Squashfs and read-only bind mounts need a writable backing directory.
     * Inspect the mounted filesystem, not the name of its image file. */
    if (filesystem.f_flag & ST_RDONLY) {
        directory = GOLD "/uks";
        if (make_directory(directory, 0755) || stat("/etc/uks", &stock) ||
            stat(directory, &shadow)) {
            return -1;
        }
        bind_required =
            stock.st_dev != shadow.st_dev || stock.st_ino != shadow.st_ino;
        if (bind_required && copy_update_keys()) {
            return -1;
        }
    }
    if (join_path(directory, "pubdevkey01.pem", key) ||
        replace_file(key, development_key, strlen(development_key), 0644)) {
        return -1;
    }
    return bind_required ? mount_update_keys() : 0;
}

int install_firmware_settings(void) {
    if (block_updates() || install_update_key() ||
        replace_file("/MNTUS_EXEC", "", 0, 0644) ||
        replace_file("/PRE_GM_DEBUGGING_FEATURES_ENABLED__REMOVE_AT_GMC",
                     "",
                     0,
                     0644)) {
        return -1;
    }
    return 0;
}

int enable_userstore_exec(void) {
#ifdef __linux__
    struct statvfs storage;
    char *remount[] =
        {"/bin/mount", "-i", "-o", "remount,exec", "/mnt/us", NULL};

    if (mounted_userstore() != 1 || statvfs("/mnt/us", &storage)) {
        return -1;
    }
    if (!(storage.f_flag & ST_NOEXEC)) {
        return 0;
    }
    if (run_program(remount, 0, NULL) || statvfs("/mnt/us", &storage)) {
        return -1;
    }
    return storage.f_flag & ST_NOEXEC ? -1 : 0;
#else
    errno = ENOSYS;
    return -1;
#endif
}
