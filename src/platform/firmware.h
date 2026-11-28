#ifndef GOLD_FIRMWARE_H
#define GOLD_FIRMWARE_H

#include <stdbool.h>

struct device;

struct root_mount {
    bool readonly;
};

extern int open_firmware(bool rootless, struct root_mount *root);
extern int close_firmware(struct root_mount *root);
extern const char *finish_firmware(const char *error, struct root_mount *root);
extern int install_firmware_settings(void);
extern int restore_updates(void);
extern int enable_userstore_exec(void);
extern int install_reset_hook(void);
extern int prepare_reset(const struct device *device);
extern int stop_job(const char *name);

#endif
