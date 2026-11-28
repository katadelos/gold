#include <string.h>
#include <unistd.h>

#include "core/files.h"
#include "core/process.h"
#include "gold.h"
#include "platform/runtime.h"

enum {
    RESUME_TIMEOUT_SECONDS = 5,
    RESCAN_TIMEOUT_SECONDS = 30
};

int read_boot_id(char boot[BOOT_ID_CAPACITY]) {
    if (read_text("/proc/sys/kernel/random/boot_id", BOOT_ID_CAPACITY, boot)) {
        return -1;
    }
    boot[strcspn(boot, "\r\n")] = 0;
    return *boot ? 0 : -1;
}

int start_oxide(bool kindle4, bool rescan) {
    char *arguments[] = {"/var/local/oxide/oxide",
                         "start",
                         rescan ? NULL : "--no-rescan",
                         NULL};

    return kindle4 ? 0 : run_program(arguments, 0, NULL);
}

int refresh_library(bool kindle4) {
    char *rescan[] = {"/var/local/oxide/oxide", "rescan", NULL};
    char *resume[] = {"/usr/bin/dbus-send",
                      "--system",
                      "/default",
                      "com.lab126.powerd.resuming",
                      "int32:1",
                      NULL};
    unsigned timeout =
        kindle4 ? RESUME_TIMEOUT_SECONDS : RESCAN_TIMEOUT_SECONDS;

    return run_program_timeout(kindle4 ? resume : rescan, timeout, 0, NULL);
}

int restart_kindle(void) {
    char *reboot[] = {"/sbin/reboot", NULL};

    /*
     * The first setup reboot loads the newly installed library integration.
     * Queue storage for that boot without exporting files still in use.
     */
    if (set_property("com.lab126.volumd", "useUsbForNetwork", 0)) {
        return -1;
    }
    display_status("You're all set",
                   "Restarting your Kindle…\n"
                   "Your apps will be in the library.",
                   DISPLAY_IDLE);
    sync();
    return run_program(reboot, 0, NULL);
}
