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

enum {
    DISPLAY_MARGIN_DIVISOR = 10,
    TITLE_SIZE_DIVISOR = 19,
    TITLE_TOP_DIVISOR = 3,
    DETAIL_SIZE_DIVISOR = 28,
    DETAIL_TOP_PERCENT = 44,
    STAGE_SIZE_DIVISOR = 38,
    BAR_TOP_PERCENT = 68,
    FOOTER_TOP_PERCENT = 90,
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
    static const char *const labels[] = {"Prepare", "Install", "Connect"};
    int status = prepare_display(display);

    if (status < 0) {
        return status;
    }
    unsigned width = display->state.view_width;
    unsigned height = display->state.view_height;
    unsigned x = width / DISPLAY_MARGIN_DIVISOR;
    unsigned y = height / 7;
    unsigned w = width / DISPLAY_MARGIN_DIVISOR;
    unsigned h = w * 7 / 5;
    unsigned pen = width / 300;
    const struct {
        FBInkRect rect;
        unsigned char shade;
    } reader[] = {
        {{x + pen, y, w - 2 * pen, h}, 0},
        {{x, y + pen, w, h - 2 * pen}, 0},
        {{x + pen, y + pen, w - 2 * pen, h - 2 * pen}, 255},
        {{x + 4 * pen, y + 4 * pen, w - 8 * pen, h - 12 * pen}, 238},
        {{x + 7 * pen, y + 11 * pen, w - 14 * pen, pen}, 153},
        {{x + 7 * pen, y + 15 * pen, w - 14 * pen, pen}, 153},
        {{x + 7 * pen, y + 19 * pen, w - 19 * pen, pen}, 153},
        {{x + w / 2 - 3 * pen, y + h - 5 * pen, 6 * pen, pen}, 0},
    };

    display->text.style = FNT_BOLD;
    display->text.size_px = width / TITLE_SIZE_DIVISOR;
    display->text.margins.top = height / TITLE_TOP_DIVISOR;
    status = fbink_print_ot(display->descriptor,
                            title,
                            &display->text,
                            &display->config,
                            NULL);
    display->config.is_cleared = false;
    for (size_t i = 0; i < ARRAY_SIZE(reader) && status >= 0; i++) {
        status = fbink_fill_rect_gray(display->descriptor,
                                      &display->config,
                                      &reader[i].rect,
                                      false,
                                      reader[i].shade);
    }
    display->text.style = FNT_REGULAR;
    display->text.size_px = width / DETAIL_SIZE_DIVISOR;
    display->text.margins.top =
        height * DETAIL_TOP_PERCENT / PERCENT_SCALE;
    display->text.margins.bottom =
        stage == DISPLAY_IDLE ? height / 10 : height / 3;
    display->config.fg_color = FG_GRAY4;
    if (status >= 0) {
        status = fbink_update_pen_colors(&display->config);
    }
    if (status >= 0 && detail && *detail) {
        status = fbink_print_ot(display->descriptor,
                                detail,
                                &display->text,
                                &display->config,
                                NULL);
    }
    display->config.fg_color = FG_BLACK;
    if (status >= 0) {
        status = fbink_update_pen_colors(&display->config);
    }
    unsigned gap = width / 50;
    unsigned segment = (width * 8 / 10 - gap * 2) / 3;

    for (unsigned i = 0; stage != DISPLAY_IDLE && i < 3 && status >= 0;
         i++) {
        FBInkRect bar = {.left = x + i * (segment + gap),
                         .top = height * BAR_TOP_PERCENT / PERCENT_SCALE,
                         .width = segment,
                         .height = width / 150};

        status = fbink_fill_rect_gray(display->descriptor,
                                      &display->config,
                                      &bar,
                                      false,
                                      i < (unsigned)stage ? 0 : 221);
        display->text.size_px = width / STAGE_SIZE_DIVISOR;
        display->text.style = i + 1 == (unsigned)stage ? FNT_BOLD
                                                       : FNT_REGULAR;
        display->text.margins.top = bar.top + width / 40;
        display->text.margins.bottom = 0;
        display->text.margins.left = bar.left;
        display->text.margins.right = width - bar.left - segment;
        if (status >= 0) {
            status = fbink_print_ot(display->descriptor,
                                    labels[i],
                                    &display->text,
                                    &display->config,
                                    NULL);
        }
    }
    display->text.size_px = width / TITLE_SIZE_DIVISOR;
    display->text.style = FNT_REGULAR;
    display->text.margins.top =
        height * FOOTER_TOP_PERCENT / PERCENT_SCALE;
    display->text.margins.bottom = 0;
    display->text.margins.left = display->text.margins.right = x;
    if (status >= 0) {
        status = fbink_print_ot(display->descriptor,
                                "Oxygen",
                                &display->text,
                                &display->config,
                                NULL);
    }
    return status < 0
               ? status
               : fbink_refresh(display->descriptor,
                               0,
                               0,
                               0,
                               0,
                               &display->config);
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
