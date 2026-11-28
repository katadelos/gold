#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "core/files.h"
#include "core/result.h"
#include "core/storage.h"
#include "gold.h"
#include "platform/device.h"
#include "platform/firmware.h"

enum {
    RESET_SCRIPT_CAPACITY = 256 * 1024
};

static const char reset_path[] = "/usr/sbin/factory_reset";
static const char reset_prefix[] =
    "#!/bin/sh\n\n"
    "/var/local/gold/bin/gold prepare-reset || exit $?\n\n";

int install_reset_hook(void) {
    const size_t prefix_length = sizeof(reset_prefix) - 1;
    char script[RESET_SCRIPT_CAPACITY + sizeof(reset_prefix) - 1];
    char *original = script + prefix_length;

    if (read_text(reset_path, RESET_SCRIPT_CAPACITY, original)) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!strncmp(original, reset_prefix, strlen(reset_prefix))) {
        return 0;
    }
    /* Migration must remove KMC's reset hook before ours is installed. */
    if (strncmp(original, "#!/bin/sh", 9) ||
        strstr(original, "/var/local/kmc/") ||
        strstr(original, GOLD "/bin/gold")) {
        errno = EINVAL;
        return -1;
    }
    memcpy(script, reset_prefix, prefix_length);
    return replace_file(reset_path,
                        script,
                        prefix_length + strlen(original),
                        0755);
}

static int remove_reset_integration(const char *script) {
    static const char *const hooks[] = {
        "/etc/upstart/gold.conf",
        "/etc/rc5.d/S94gold",
        "/etc/init.d/gold",
    };
    const char *original = script + strlen(reset_prefix);

    if (restore_updates()) {
        return -1;
    }
    for (size_t i = 0; i < ARRAY_SIZE(hooks); i++) {
        if (remove_file(hooks[i])) {
            return -1;
        }
    }
    return replace_file(reset_path, original, strlen(original), 0755);
}

static int reset_firmware(void) {
    struct root_mount root;
    char script[RESET_SCRIPT_CAPACITY];

    if (read_text(reset_path, sizeof(script), script) ||
        strncmp(script, reset_prefix, strlen(reset_prefix))) {
        return failure("reset", "Cannot identify the factory reset hook");
    }
    if (open_firmware(false, &root)) {
        return failure("reset", "Cannot remount firmware writable");
    }
    if (remove_reset_integration(script)) {
        if (close_firmware(&root)) {
            fputs("Cannot restore firmware mount mode after reset failure\n",
                  stderr);
        }
        return failure("reset",
                       "Cannot prepare factory reset; retry the reset");
    }
    /* The stock script continues the reset. Its open inode prevents a
     * read-only remount here; stock reset owns the remaining mounts. */
    sync();
    return puts("{\"success\":true}") == EOF;
}

int prepare_reset(const struct device *device) {
    struct inspection info;
    int connection_lock, installer_lock, status;

    if (require_kindle(device)) {
        return failure("permission", "Reset preparation requires a Kindle");
    }
    if (inspect_device(device, &info)) {
        return failure("reset", "Cannot inspect installation mode");
    }
    /* Stock reset wipes /var/local, including the rootless app registration.
     * There are no firmware hooks or binaries to restore in this mode. */
    if (info.rootless) {
        return puts("{\"success\":true}") == EOF;
    }
    connection_lock = lock_operation(GOLD "/connection.lock");
    if (connection_lock < 0) {
        return failure("reset", "Disconnect Oxygen before resetting");
    }
    installer_lock = lock_operation(GOLD "/bootstrap.lock");
    status = installer_lock < 0
                 ? failure("reset", "Wait for installation to finish")
                 : reset_firmware();
    if (installer_lock >= 0) {
        close(installer_lock);
    }
    close(connection_lock);
    return status;
}
