#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/files.h"
#include "core/storage.h"
#include "gold.h"
#include "install/bundle.h"
#include "platform/assets.h"
#include "platform/device.h"
#include "platform/firmware.h"
#include "platform/integration.h"
#include "platform/registry.h"
#include "platform/runtime.h"

enum file_policy {
    COPY_CONTENTS,
    BACKUP_ORIGINAL,
    PRESERVE_JAR,
};

struct integration_file {
    const char *source;
    const char *target;
    mode_t mode;
    enum file_policy policy;
};

struct jar_backup {
    char path[PATH_MAX];
    bool moved;
};

static int make_payload_parent(const char *target) {
    char parent[PATH_MAX];

    if (parent_path(target, parent)) {
        return -1;
    }
    return make_directory(parent, 0755);
}

static int restore_permissions(const char *path, mode_t mode) {
    if (chown(path, 0, 0)) {
        return -1;
    }
    return chmod(path, mode);
}

int install_payload(const struct bundle *bundle) {
    for (size_t i = 0; i < bundle->count; i++) {
        const struct payload_file *file = &bundle->files[i];
        char target[PATH_MAX];
        int source;
        int status;

        if (join_path(GOLD, file->destination, target) ||
            make_payload_parent(target)) {
            return -1;
        }
        source = bundle_file(bundle->directory, file->source);
        if (source < 0) {
            return -1;
        }
        status = copy_descriptor(source, target, file->mode);
        close(source);
        if (status) {
            return -1;
        }
    }
    if (remove_file(GOLD "/bin/gold-priv") || restore_payload(bundle)) {
        return -1;
    }
    return write_record(GOLD "/manifest.json", bundle->manifest, 0600);
}

int restore_payload(const struct bundle *bundle) {
    for (size_t i = 0; i < bundle->count; i++) {
        const struct payload_file *file = &bundle->files[i];
        char target[PATH_MAX];
        char *separator;
        struct stat metadata;

        if (join_path(GOLD, file->destination, target) ||
            check_parent(target)) {
            return -1;
        }
        if (lstat(target, &metadata) || !S_ISREG(metadata.st_mode) ||
            restore_permissions(target, file->mode)) {
            return -1;
        }
        separator = strrchr(target, '/');
        while (separator && separator >= target + strlen(GOLD)) {
            *separator = 0;
            if (restore_permissions(target, 0755)) {
                return -1;
            }
            separator = strrchr(target, '/');
        }
    }
    return 0;
}

static int preserve_jar(const char *target, struct jar_backup *backup) {
    char marker[PATH_MAX];
    char boot[BOOT_ID_CAPACITY];
    char previous_boot[BOOT_ID_CAPACITY];
    struct stat metadata;
    int length;

    length = snprintf(backup->path,
                      sizeof(backup->path),
                      "%s.oxygen-previous",
                      target);
    if (length < 0 || (size_t)length >= sizeof(backup->path)) {
        return -1;
    }
    length = snprintf(marker, sizeof(marker), "%s.boot", backup->path);
    if (length < 0 || (size_t)length >= sizeof(marker) || read_boot_id(boot)) {
        return -1;
    }
    if (lstat(target, &metadata)) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!lstat(backup->path, &metadata)) {
        if (read_text(marker, sizeof(previous_boot), previous_boot)) {
            return -1;
        }
        if (!strcmp(boot, previous_boot)) {
            errno = EBUSY;
            return -1;
        }
        if (remove_file(backup->path)) {
            return -1;
        }
    } else if (errno != ENOENT) {
        return -1;
    }
    if (replace_file(marker, boot, strlen(boot), 0600) ||
        rename(target, backup->path)) {
        return -1;
    }
    backup->moved = true;
    return 0;
}

static int backup_original(const char *path) {
    char saved[PATH_MAX];

    if (join_path(GOLD "/original", path + 1, saved)) {
        return -1;
    }
    int present = path_present(saved);

    if (present) {
        return present > 0 ? 0 : -1;
    }
    present = path_present(path);
    if (present <= 0) {
        return present;
    }
    if (make_payload_parent(saved)) {
        return -1;
    }
    return copy_file(path, saved, 0600);
}

static int install_file(const struct integration_file *file) {
    struct jar_backup backup = {0};
    struct stat metadata;
    int equal;

    if (file->policy == BACKUP_ORIGINAL && backup_original(file->target)) {
        return -1;
    }
    equal = files_equal(file->source, file->target);
    if (equal < 0) {
        return -1;
    }
    /* Preserve an already correct immutable helper throughout repair. */
    if (equal && !lstat(file->target, &metadata) && metadata.st_uid == 0 &&
        metadata.st_gid == 0 && (metadata.st_mode & 07777) == file->mode) {
        return 0;
    }
    if (make_payload_parent(file->target) || make_mutable(file->target)) {
        return -1;
    }
    /* Keep an open JAR linked until reboot. Equal contents need no backup. */
    if (!equal && file->policy == PRESERVE_JAR &&
        preserve_jar(file->target, &backup)) {
        return -1;
    }
    if ((equal || !copy_file(file->source, file->target, file->mode)) &&
        !restore_permissions(file->target, file->mode)) {
        return 0;
    }
    if (backup.moved && rename(backup.path, file->target)) {
        fprintf(stderr, "Cannot restore previous JAR: %s\n", file->target);
    }
    return -1;
}

static int install_files(const struct integration_file *files, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (install_file(&files[i])) {
            return -1;
        }
    }
    return 0;
}

static int install_init_link(void) {
    char target[128];
    ssize_t length = readlink("/etc/rc5.d/S94gold", target, sizeof(target) - 1);

    if (length >= 0) {
        target[length] = 0;
        return strcmp(target, "../init.d/gold") ? -1 : 0;
    }
    if (errno != ENOENT) {
        return -1;
    }
    return symlink("../init.d/gold", "/etc/rc5.d/S94gold");
}

int restore_integration(const struct integration_config *config) {
    static const struct integration_file binaries[] = {
        {GOLD "/bin/oxide", "/var/local/oxide/oxide", 0755, COPY_CONTENTS},
        {GOLD "/bin/oxide-su", "/var/local/su", 04755, COPY_CONTENTS},
    };
    static const struct integration_file kindle4_jars[] = {
        {GOLD "/lib/oxide.jar",
         "/opt/amazon/ebook/lib/oxide.jar",
         0644,
         PRESERVE_JAR},
        {GOLD "/lib/oxide-booklet.jar",
         "/opt/amazon/ebook/booklet/oxide.jar",
         0644,
         PRESERVE_JAR},
    };
    static const char *const previous_integration[] = {
        "/opt/amazon/ebook/lib/sh-integration-k4.jar",
        "/opt/amazon/ebook/booklet/sh-integration-k4.jar",
        "/opt/amazon/ebook/bin/sh-integration-k4-run",
    };

    if (install_files(binaries, ARRAY_SIZE(binaries))) {
        return -1;
    }
    /* Stock boot recursively changes /var/local group ownership and clears
     * setuid. Protect the Oxide helper in every installation mode. */
    if (make_immutable("/var/local/su")) {
        return -1;
    }
    if (config->mode.rootless) {
        return install_appmgr_hook();
    }
    if (!config->kindle4) {
        if (replace_file("/etc/upstart/gold.conf",
                         gold_upstart,
                         strlen(gold_upstart),
                         0644)) {
            return -1;
        }
        return remove_file("/etc/upstart/gold-mods.conf");
    }
    if (install_files(kindle4_jars, ARRAY_SIZE(kindle4_jars))) {
        return -1;
    }
    for (size_t i = 0; i < ARRAY_SIZE(previous_integration); i++) {
        if (remove_file(previous_integration[i])) {
            return -1;
        }
    }
    if (replace_file("/etc/init.d/gold", gold_init, strlen(gold_init), 0755)) {
        return -1;
    }
    return install_init_link();
}

static int install_library_controls(const struct integration_config *config) {
    static const struct integration_file controls[] = {
        {GOLD "/share/oxygen/Oxygen.sh",
         "/mnt/us/documents/Oxygen.sh",
         0755,
         COPY_CONTENTS},
        {GOLD "/share/oxygen/control.sh",
         "/mnt/us/extensions/oxygen/control.sh",
         0755,
         COPY_CONTENTS},
        {GOLD "/share/oxygen/config.xml",
         "/mnt/us/extensions/oxygen/config.xml",
         0644,
         COPY_CONTENTS},
        {GOLD "/share/oxygen/menu.json",
         "/mnt/us/extensions/oxygen/menu.json",
         0644,
         COPY_CONTENTS},
    };
    static const struct integration_file kindle4_files[] = {
        {GOLD "/share/k4/cacerts",
         "/usr/java/lib/security/cacerts",
         0644,
         BACKUP_ORIGINAL},
        {GOLD "/share/k4/ca-certificates.crt",
         "/etc/ssl/certs/ca-certificates.crt",
         0644,
         BACKUP_ORIGINAL},
        {GOLD "/share/k4/KUAL-KDK-1.0.azw2",
         "/mnt/us/documents/KUAL-KDK-1.0.azw2",
         0644,
         COPY_CONTENTS},
    };

    if (mounted_userstore() != 1 ||
        (!config->mode.minimal &&
         install_files(controls, ARRAY_SIZE(controls)))) {
        return -1;
    }
    if (!config->kindle4) {
        return 0;
    }
    return install_files(kindle4_files, ARRAY_SIZE(kindle4_files));
}

static int install_kindlets(void) {
    static const struct integration_file jar = {
        GOLD "/kindlet/json_simple-1.1.jar",
        "/opt/amazon/ebook/lib/json_simple-1.1.jar",
        0644,
        PRESERVE_JAR,
    };
    const char *keystore = "/var/local/java/keystore/developer.keystore";
    struct stat metadata;

    /* Newer firmware has no Kindlet runtime. Do not create a fake one. */
    if (stat("/opt/amazon/ebook/lib", &metadata)) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!S_ISDIR(metadata.st_mode)) {
        return -1;
    }
    if (make_directory(GOLD "/kindlet", 0755) ||
        make_directory("/var/local/java/keystore", 0755) ||
        replace_file(jar.source, kindlet_jar, kindlet_jar_size, 0644) ||
        backup_original(jar.target) || backup_original(keystore) ||
        install_file(&jar) ||
        replace_file(keystore, kindlet_keystore, kindlet_keystore_size, 0644)) {
        return -1;
    }
    return chown(keystore, 0, 0);
}

const char *configure_integration(const struct integration_config *config,
                                  bool installing) {
    if (!config->mode.rootless && install_firmware_settings()) {
        return "Cannot install firmware settings";
    }
    if (installing && !config->kindle4 && replace_scriptlets()) {
        return "Cannot replace old scriptlet registrations";
    }
    if ((installing && install_library_controls(config)) ||
        restore_integration(config)) {
        return "Cannot install library integration";
    }
    if (!config->mode.rootless && install_kindlets()) {
        return "Cannot install Kindlet support";
    }
    return NULL;
}
