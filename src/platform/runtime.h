#ifndef GOLD_RUNTIME_H
#define GOLD_RUNTIME_H

#include <sys/types.h>

#include "gold.h"
#include "platform/lipc.h"

enum {
    BOOT_ID_CAPACITY = 64,
    INPUT_DEVICE_LIMIT = 32
};

struct screen {
    char boot[BOOT_ID_CAPACITY];
    unsigned long long started;
    pid_t manager;
    bool pillow;
    bool restore_sleep;
    int input[INPUT_DEVICE_LIMIT];
    size_t input_count;
};

enum display_stage {
    DISPLAY_IDLE,
    DISPLAY_PREPARE,
    DISPLAY_INSTALL,
    DISPLAY_CONNECT,
};

extern int hold_awake(void);
extern void release_awake(void);
extern int set_usb_mode(int mode);
extern int hold_screen(bool kindle4, struct screen *screen);
extern int release_screen(struct screen *screen);
extern int recover_screen(void);
extern int display_status(const char *title,
                          const char *detail,
                          enum display_stage stage);
extern int display_setup_error(const char *message);
extern int refresh_library(bool kindle4);
extern int start_oxide(bool kindle4, bool rescan);
extern int read_boot_id(char boot[BOOT_ID_CAPACITY]);
extern int restart_kindle(void);

#endif
