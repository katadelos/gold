#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/input.h>
#include <sys/ioctl.h>
#endif

#include "cJSON.h"
#include "core/files.h"
#include "core/json.h"
#include "core/storage.h"
#include "gold.h"
#include "platform/device.h"
#include "platform/runtime.h"

struct process_identity {
    pid_t pid;
    char name[32];
    char state;
    unsigned long long started;
};

enum manager_state {
    MANAGER_ERROR = -1,
    MANAGER_FOUND,
    MANAGER_MISSING,
};

enum {
    PROCESS_STATE_FIELD = 3,
    PROCESS_START_FIELD = 22,
    MANAGER_START_POLL_NANOSECONDS = 500000000,
    MANAGER_START_ATTEMPTS = 120,
    MANAGER_STOP_POLL_NANOSECONDS = 10000000,
    MANAGER_STOP_ATTEMPTS = 50,
};

#ifdef __linux__
enum {
    INPUT_WORD_BITS = sizeof(unsigned long) * CHAR_BIT
};

struct input_capabilities {
    unsigned long axes[(ABS_CNT + INPUT_WORD_BITS - 1) / INPUT_WORD_BITS];
    unsigned long keys[(KEY_CNT + INPUT_WORD_BITS - 1) / INPUT_WORD_BITS];
#ifdef EVIOCGPROP
    unsigned long
        properties[(INPUT_PROP_CNT + INPUT_WORD_BITS - 1) / INPUT_WORD_BITS];
#endif
};

#endif

static bool process_stopped(const struct process_identity *process) {
    return process->state == 'T' || process->state == 't';
}

static int read_process(pid_t pid, struct process_identity *process) {
    char path[64];
    char text[4096];
    char *name_end;
    char *name_begin;
    char *cursor;
    char *field;

    snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);
    if (read_text(path, sizeof(text), text)) {
        return -1;
    }
    name_end = strrchr(text, ')');
    name_begin = strchr(text, '(');
    if (!name_begin || !name_end || name_end <= name_begin ||
        name_end - name_begin >= (ptrdiff_t)sizeof(process->name)) {
        return -1;
    }
    memcpy(process->name, name_begin + 1, (size_t)(name_end - name_begin - 1));
    process->name[name_end - name_begin - 1] = 0;
    field = strtok_r(name_end + 2, " ", &cursor);
    process->state = field ? field[0] : 0;
    for (unsigned index = PROCESS_STATE_FIELD;
         field && index < PROCESS_START_FIELD;
         index++) {
        field = strtok_r(NULL, " ", &cursor);
    }
    if (!field) {
        return -1;
    }
    char *number_end;

    process->started = strtoull(field, &number_end, 10);
    process->pid = pid;
    return *number_end ? -1 : 0;
}

static bool read_same_process(pid_t pid,
                              unsigned long long started,
                              struct process_identity *process) {
    return pid && !read_process(pid, process) && process->started == started;
}

static enum manager_state find_manager(bool kindle4,
                                       struct process_identity *manager) {
    DIR *directory = opendir("/proc");
    struct dirent *entry;
    const char *name = kindle4 ? "cvm" : "awesome";
    enum manager_state status = MANAGER_MISSING;

    if (!directory) {
        return MANAGER_ERROR;
    }
    while ((entry = readdir(directory))) {
        char *number_end;
        long pid = strtol(entry->d_name, &number_end, 10);

        if (*number_end || pid <= 0 || pid > INT_MAX) {
            continue;
        }
        if (read_process((pid_t)pid, manager) || strcmp(manager->name, name)) {
            continue;
        }
        status = process_stopped(manager) ? MANAGER_ERROR : MANAGER_FOUND;
        break;
    }
    closedir(directory);
    return status;
}

static int wait_for_manager(bool kindle4, struct process_identity *manager) {
    struct timespec delay = {.tv_nsec = MANAGER_START_POLL_NANOSECONDS};

    for (unsigned attempt = 0; attempt < MANAGER_START_ATTEMPTS; attempt++) {
        enum manager_state status = find_manager(kindle4, manager);

        if (status != MANAGER_MISSING) {
            return status;
        }
        nanosleep(&delay, NULL);
    }
    return -1;
}

static int stop_manager(const struct process_identity *manager) {
    struct process_identity current;
    struct timespec delay = {.tv_nsec = MANAGER_STOP_POLL_NANOSECONDS};

    if (!read_same_process(manager->pid, manager->started, &current) ||
        process_stopped(&current) || kill(manager->pid, SIGSTOP)) {
        return -1;
    }
    for (unsigned attempt = 0; attempt < MANAGER_STOP_ATTEMPTS; attempt++) {
        if (!read_same_process(manager->pid, manager->started, &current)) {
            return -1;
        }
        if (process_stopped(&current)) {
            return 0;
        }
        nanosleep(&delay, NULL);
    }
    return -1;
}

static int save_screen(const struct screen *screen) {
    cJSON *record = cJSON_CreateObject();
    char started[32];
    int status;

    if (!record) {
        return -1;
    }
    snprintf(started, sizeof(started), "%llu", screen->started);
    cJSON_AddStringToObject(record, "boot", screen->boot);
    cJSON_AddNumberToObject(record, "manager", screen->manager);
    cJSON_AddStringToObject(record, "started", started);
    cJSON_AddBoolToObject(record, "pillow", screen->pillow);
    cJSON_AddBoolToObject(record, "restoreSleep", screen->restore_sleep);
    status = write_record(GOLD "/screen.json", record, 0600);
    cJSON_Delete(record);
    return status;
}

static int read_screen(const cJSON *record, struct screen *screen) {
    const char *started = json_string(record, "started");
    double manager_pid = json_number(record, "manager");
    char *number_end;

    if (json_read_string(record, "boot", sizeof(screen->boot), screen->boot) ||
        !screen->boot[0] || !started || !*started ||
        strspn(started, "0123456789") != strlen(started) ||
        !(manager_pid > 0 && manager_pid <= INT_MAX) ||
        manager_pid != (pid_t)manager_pid ||
        json_read_bool(record, "pillow", &screen->pillow) ||
        json_read_bool(record, "restoreSleep", &screen->restore_sleep)) {
        return -1;
    }
    screen->manager = (pid_t)manager_pid;
    errno = 0;
    screen->started = strtoull(started, &number_end, 10);
    return *number_end || errno == ERANGE ? -1 : 0;
}

#ifdef __linux__
static bool input_bit(const unsigned long *bits, unsigned code) {
    return (bits[code / INPUT_WORD_BITS] >> (code % INPUT_WORD_BITS)) & 1UL;
}

static bool user_input(int descriptor, bool kindle4) {
    struct input_capabilities capabilities = {0};
    const unsigned long *axes = capabilities.axes;
    char name[128];
    bool coordinates;

    if (kindle4) {
        return ioctl(descriptor, EVIOCGNAME(sizeof(name)), name) >= 0 &&
               (!strcmp(name, "tequila-keypad") || !strcmp(name, "fiveway"));
    }
    if (ioctl(descriptor,
              EVIOCGBIT(EV_ABS, sizeof(capabilities.axes)),
              capabilities.axes) < 0) {
        return false;
    }
    coordinates = (input_bit(axes, ABS_X) && input_bit(axes, ABS_Y)) ||
                  (input_bit(axes, ABS_MT_POSITION_X) &&
                   input_bit(axes, ABS_MT_POSITION_Y));
    if (!coordinates) {
        return false;
    }
#ifdef EVIOCGPROP
    ioctl(descriptor,
          EVIOCGPROP(sizeof(capabilities.properties)),
          capabilities.properties);
    if (input_bit(capabilities.properties, INPUT_PROP_POINTER)) {
        return false;
    }
    if (input_bit(capabilities.properties, INPUT_PROP_DIRECT)) {
        return true;
    }
#endif
    return ioctl(descriptor,
                 EVIOCGBIT(EV_KEY, sizeof(capabilities.keys)),
                 capabilities.keys) >= 0 &&
           input_bit(capabilities.keys, BTN_TOUCH);
}

static int grab_input_device(struct screen *screen,
                             const char *name,
                             bool kindle4) {
    char path[PATH_MAX];
    int descriptor, status = 0;

    if (join_path("/dev/input", name, path)) {
        return -1;
    }
    descriptor = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (descriptor < 0) {
        return -1;
    }
    if (!user_input(descriptor, kindle4)) {
        goto close_device;
    }
    if (screen->input_count == ARRAY_SIZE(screen->input) ||
        ioctl(descriptor, EVIOCGRAB, 1)) {
        status = -1;
        goto close_device;
    }
    screen->input[screen->input_count++] = descriptor;
    return 0;

close_device:
    close(descriptor);
    return status;
}
#endif

static int grab_input(struct screen *screen, bool kindle4) {
#ifdef __linux__
    DIR *directory = opendir("/dev/input");
    struct dirent *entry;
    int status = 0;

    if (!directory) {
        return -1;
    }
    while (!status && (entry = readdir(directory))) {
        if (!strncmp(entry->d_name, "event", 5)) {
            status = grab_input_device(screen, entry->d_name, kindle4);
        }
    }
    closedir(directory);
    return status || !screen->input_count ? -1 : 0;
#else
    (void)screen;
    (void)kindle4;
    errno = ENOSYS;
    return -1;
#endif
}

static int resume_manager(const struct screen *screen) {
    struct process_identity current;

    return read_same_process(screen->manager, screen->started, &current)
               ? kill(screen->manager, SIGCONT)
               : 0;
}

int release_screen(struct screen *screen) {
    char boot[BOOT_ID_CAPACITY];
    int status = 0;

    for (size_t i = 0; i < screen->input_count; i++) {
        close(screen->input[i]);
    }
    screen->input_count = 0;
    if (read_boot_id(boot)) {
        return -1;
    }
    if (!strcmp(screen->boot, boot)) {
        status = resume_manager(screen);
        if (screen->pillow) {
            status |= set_text_property("com.lab126.pillow",
                                        "disableEnablePillow",
                                        "enable");
        }
        if (screen->restore_sleep) {
            status |=
                set_property("com.lab126.powerd", "preventScreenSaver", 0);
        }
    }
    if (status || remove_file(GOLD "/screen.json")) {
        return -1;
    }
    *screen = (struct screen){0};
    return 0;
}

int recover_screen(void) {
    const struct device device = {.root = "/"};
    struct screen screen = {0};
    cJSON *record;
    int found = read_record(&device, GOLD "/screen.json", &record);
    int status = -1;

    if (found <= 0) {
        return found;
    }
    if (!read_screen(record, &screen)) {
        status = release_screen(&screen);
    }
    cJSON_Delete(record);
    return status;
}

int hold_screen(bool kindle4, struct screen *screen) {
    struct process_identity manager;
    int sleep_prevented;

    *screen = (struct screen){0};
    if (read_boot_id(screen->boot) || wait_for_manager(kindle4, &manager)) {
        return -1;
    }
    if (get_property("com.lab126.powerd",
                     "preventScreenSaver",
                     &sleep_prevented) ||
        (sleep_prevented != 0 && sleep_prevented != 1)) {
        return -1;
    }
    screen->manager = manager.pid;
    screen->started = manager.started;
    screen->restore_sleep = !sleep_prevented;
    screen->pillow = !kindle4;
    /* Recovery records intent before changing another process's state. */
    if (save_screen(screen)) {
        return -1;
    }
    if (grab_input(screen, kindle4) ||
        (screen->restore_sleep &&
         set_property("com.lab126.powerd", "preventScreenSaver", 1)) ||
        (screen->pillow && set_text_property("com.lab126.pillow",
                                             "disableEnablePillow",
                                             "disable")) ||
        stop_manager(&manager)) {
        release_screen(screen);
        return -1;
    }
    return 0;
}
