#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef GOLD_DEVICE
#include <fbink.h>
#endif

#include "gold.h"
#include "platform/runtime.h"

#ifdef GOLD_DEVICE
struct display {
    int descriptor;
    FBInkConfig config;
    FBInkState state;
    FBInkOTConfig text;
};

struct display_text {
    const char *text;
    unsigned size_px;
    unsigned top;
    bool bold;
};

enum {
    DISPLAY_MARGIN_DIVISOR = 10,
    TITLE_SIZE_DIVISOR = 19,
    TITLE_TOP_DIVISOR = 3,
    DETAIL_SIZE_DIVISOR = 28,
    DETAIL_TOP_PERCENT = 44,
    STAGE_SIZE_DIVISOR = 38,
    STAGE_TOP_PERCENT = 78,
    PERCENT_SCALE = 100,
};

static int prepare_display(struct display *display) {
    int status = fbink_init(display->descriptor, &display->config);

    if (status < 0) {
        return status;
    }
    status = fbink_add_ot_font("/usr/java/lib/fonts/Helvetica_LT_65_Medium.ttf",
                               FNT_REGULAR);
    if (status < 0) {
        return status;
    }
    status = fbink_add_ot_font("/usr/java/lib/fonts/Helvetica_LT_75_Bold.ttf",
                               FNT_BOLD);
    if (status < 0) {
        return status;
    }
    fbink_get_state(&display->config, &display->state);
    display->text = (FBInkOTConfig){
        .no_truncation = true,
        .margins =
            {
                .left = display->state.view_width / DISPLAY_MARGIN_DIVISOR,
                .right = display->state.view_width / DISPLAY_MARGIN_DIVISOR,
            },
    };
    return 0;
}

static int draw_status(struct display *display,
                       const char *title,
                       const char *detail,
                       enum display_stage stage) {
    static const char *const stages[] = {
        "",
        "1 of 3  Prepare",
        "2 of 3  Install",
        "3 of 3  Connect",
    };
    int status = prepare_display(display);

    if (status < 0) {
        return status;
    }
    unsigned width = display->state.view_width;
    unsigned height = display->state.view_height;
    const struct display_text lines[] = {
        {title, width / TITLE_SIZE_DIVISOR, height / TITLE_TOP_DIVISOR, true},
        {detail,
         width / DETAIL_SIZE_DIVISOR,
         height * DETAIL_TOP_PERCENT / PERCENT_SCALE,
         false},
        {stages[stage],
         width / STAGE_SIZE_DIVISOR,
         height * STAGE_TOP_PERCENT / PERCENT_SCALE,
         false},
    };
    size_t count =
        stage == DISPLAY_IDLE ? ARRAY_SIZE(lines) - 1 : ARRAY_SIZE(lines);

    for (size_t i = 0; i < count; i++) {
        const struct display_text *line = &lines[i];

        display->text.style = line->bold ? FNT_BOLD : FNT_REGULAR;
        display->text.size_px = line->size_px;
        display->text.margins.top = line->top;
        status = fbink_print_ot(display->descriptor,
                                line->text,
                                &display->text,
                                &display->config,
                                NULL);
        if (status < 0) {
            return status;
        }
        display->config.is_cleared = false;
    }
    return fbink_refresh(display->descriptor, 0, 0, 0, 0, &display->config);
}

int display_status(const char *title,
                   const char *detail,
                   enum display_stage stage) {
    struct display display = {
        .config = {.is_quiet = true,
                   .to_syslog = true,
                   .is_cleared = true,
                   .no_refresh = true},
    };
    int status;
    int fonts_status;
    int close_status;

    if (stage < DISPLAY_IDLE || stage > DISPLAY_CONNECT) {
        errno = EINVAL;
        return -1;
    }
    display.descriptor = fbink_open();
    if (display.descriptor < 0) {
        errno = -display.descriptor;
        return -1;
    }
    status = draw_status(&display, title, detail, stage);
    fonts_status = fbink_free_ot_fonts();
    close_status = fbink_close(display.descriptor);
    if (status >= 0) {
        status = fonts_status < 0 ? fonts_status : close_status;
    }
    if (status < 0) {
        errno = -status;
        return -1;
    }
    return 0;
}
#else
int display_status(const char *title,
                   const char *detail,
                   enum display_stage stage) {
    (void)title;
    (void)detail;
    (void)stage;
    errno = ENOSYS;
    return -1;
}
#endif

int display_setup_error(const char *message) {
    static const char suffix[] =
        "\n\nYou can reconnect USB.\nLog: gold/bootstrap.log";
    size_t length = strlen(message) + sizeof(suffix);
    char *detail = malloc(length);
    int status;

    if (!detail) {
        return -1;
    }
    snprintf(detail, length, "%s%s", message, suffix);
    status = display_status("Setup paused", detail, DISPLAY_IDLE);
    free(detail);
    return status;
}
