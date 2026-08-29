#include "md_viewer.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "bsp/input.h"
#include "chakrapetchmedium.h"
#include "common/display.h"
#include "common/theme.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "icons.h"
#include "markdown.h"
#include "message_dialog.h"
#include "monofont.h"
#include "pax_gfx.h"
#include "pax_text.h"

static char const TAG[] = "md_viewer";

#define SCROLLBAR_WIDTH 6
#define CONTENT_MARGIN  10
// Vertical breathing room between the content viewport and the header's/
// footer's separator lines, so scrolled content (images especially) never
// looks like it's touching or clipping into them.
#define CONTENT_VPAD    6
// How deep links to other documents can be followed before the reader
// refuses to descend any further.
#define MAX_DEPTH       8
// Overlap kept between two pages when paging with PgUp/PgDn, so the reader
// doesn't lose their place at the seam.
#define PAGE_OVERLAP    24
// Longest document path the reader keeps track of.
#define VIEWER_PATH_MAX 256

typedef struct {
    md_document_t* doc;
    int            scroll_y;
    int            max_scroll;
    int            view_height;
    ptrdiff_t      highlighted_link;
} viewer_state_t;

// Full redraw: header/footer/background plus the markdown content viewport
// and its scrollbar. The caller's scroll position and link selection are
// re-applied every call, so a redraw always reflects the current state
// without needing a relayout.
static void draw_frame(pax_buf_t* buffer, gui_theme_t* theme, viewer_state_t const* state, char const* title,
                       int header_height) {
    gui_element_icontext_t header_left[]  = {{get_icon(ICON_FILE), (char*)title}};
    gui_element_icontext_t footer_left[]  = {{get_icon(ICON_ESC), "Back"}};
    gui_element_icontext_t footer_right[] = {
        {NULL, "\xE2\x86\x91 / \xE2\x86\x93 Scroll | \xE2\x86\x90 / \xE2\x86\x92 Link | \xE2\x8F\x8E Open"}};

    render_base_screen_statusbar(buffer, theme, true, true, true, header_left, 1, footer_left, 1, footer_right, 1);

    pax_vec2i gfx_size    = {(int)pax_buf_get_width(buffer), (int)pax_buf_get_height(buffer)};
    int       content_top = header_height + CONTENT_VPAD;
    int       content_x   = CONTENT_MARGIN;

    pax_recti prev_clip = pax_get_clip(buffer);
    pax_set_clip(buffer, (pax_recti){0, content_top, gfx_size.x, state->view_height});

    if (state->doc) {
        md_document_draw(state->doc, buffer, content_x, content_top, state->scroll_y, state->view_height,
                         theme->palette.color_highlight_primary, state->highlighted_link);

        int content_height = md_document_height(state->doc);
        if (content_height > state->view_height) {
            int track_x = gfx_size.x - CONTENT_MARGIN - SCROLLBAR_WIDTH;
            pax_simple_rect(buffer, pax_col_argb(60, 0, 0, 0), track_x, content_top, SCROLLBAR_WIDTH,
                            state->view_height);
            int thumb_h = state->view_height * state->view_height / content_height;
            if (thumb_h < 16) {
                thumb_h = 16;
            }
            int thumb_y =
                content_top +
                (state->max_scroll > 0 ? (state->view_height - thumb_h) * state->scroll_y / state->max_scroll : 0);
            pax_simple_rect(buffer, theme->palette.color_highlight_primary, track_x, thumb_y, SCROLLBAR_WIDTH, thumb_h);
        }
    }

    pax_set_clip(buffer, prev_clip);
    display_blit_buffer(buffer);
}

static void clamp_scroll(viewer_state_t* state) {
    if (state->scroll_y > state->max_scroll) {
        state->scroll_y = state->max_scroll;
    }
    if (state->scroll_y < 0) {
        state->scroll_y = 0;
    }
}

// Scrolls just far enough to bring the highlighted link fully into view.
static void scroll_to_link(viewer_state_t* state) {
    if (!state->doc || state->highlighted_link < 0) {
        return;
    }
    md_link_t const* link = md_document_link(state->doc, (size_t)state->highlighted_link);
    if (!link) {
        return;
    }
    int const margin = 8;
    if (link->bounds.y - margin < state->scroll_y) {
        state->scroll_y = link->bounds.y - margin;
    } else if (link->bounds.y + link->bounds.h + margin > state->scroll_y + state->view_height) {
        state->scroll_y = link->bounds.y + link->bounds.h + margin - state->view_height;
    }
    clamp_scroll(state);
}

static bool href_is_remote(char const* href) {
    return strstr(href, "://") != NULL || strncmp(href, "mailto:", 7) == 0;
}

static bool href_is_markdown(char const* href) {
    char const* dot = strrchr(href, '.');
    if (!dot) {
        return false;
    }
    return strcasecmp(dot, ".md") == 0 || strcasecmp(dot, ".markdown") == 0;
}

// The last path component, for the header.
static char const* basename_of(char const* path) {
    char const* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

// Handles a link the user opened. Returns true (with `next_path` filled) if
// it points at another local Markdown document that should be opened.
static bool follow_link(md_document_t const* doc, char const* href, char* next_path, size_t next_path_size) {
    if (href_is_remote(href)) {
        // There's no browser to hand this to, so show it instead - long
        // enough to read off the screen and type in elsewhere.
        message_dialog(get_icon(ICON_INFO), "External link", href, "OK");
        return false;
    }
    if (!href_is_markdown(href)) {
        message_dialog(get_icon(ICON_INFO), "Link", href, "OK");
        return false;
    }
    md_resolve_path(md_document_path(doc), href, strlen(href), next_path, next_path_size);
    return true;
}

void md_viewer_run(char const* path) {
    pax_buf_t*    buffer            = display_get_buffer();
    QueueHandle_t input_event_queue = NULL;
    ESP_ERROR_CHECK(bsp_input_get_queue(&input_event_queue));

    gui_theme_t* theme         = get_theme();
    int          header_height = theme->header.height + theme->header.vertical_margin * 2;
    int          footer_height = theme->footer.height + theme->footer.vertical_margin * 2;

    pax_vec2i gfx_size      = {(int)pax_buf_get_width(buffer), (int)pax_buf_get_height(buffer)};
    int       view_height   = gfx_size.y - header_height - footer_height - 2 * CONTENT_VPAD;
    int       content_width = gfx_size.x - CONTENT_MARGIN * 2 - SCROLLBAR_WIDTH;

    md_style_t style = {
        .font                = &chakrapetchmedium,
        .font_mono           = monofont,
        .base_size           = 16,
        .fg_col              = theme->palette.color_foreground,
        .muted_col           = pax_col_lerp(140, theme->palette.color_foreground, theme->palette.color_background),
        .link_col            = theme->palette.color_highlight_tertiary,
        .code_bg_col         = theme->palette.color_active_background,
        .table_header_bg_col = theme->palette.color_active_background,
    };

    // Documents opened from links form a back stack: only the paths and
    // scroll positions are kept, and a document is re-laid-out when the user
    // comes back to it. That costs a reload but keeps just one document in
    // memory at a time.
    // Static rather than automatic: the main task's stack is a scarcer
    // resource than flash, and only one reader runs at a time.
    static char history[MAX_DEPTH][VIEWER_PATH_MAX];
    static int  history_scroll[MAX_DEPTH];
    int         depth = 0;

    char current[VIEWER_PATH_MAX];
    snprintf(current, sizeof(current), "%s", path);
    int restore_scroll = 0;

    while (1) {
        viewer_state_t state = {0};
        state.view_height    = view_height;
        state.doc            = md_document_load(current, content_width, &style);
        if (!state.doc) {
            message_dialog(get_icon(ICON_ERROR), "Cannot open document", current, "OK");
            if (depth == 0) {
                return;
            }
            depth--;
            snprintf(current, sizeof(current), "%s", history[depth]);
            restore_scroll = history_scroll[depth];
            continue;
        }

        state.max_scroll = md_document_height(state.doc) - view_height;
        if (state.max_scroll < 0) {
            state.max_scroll = 0;
        }
        state.scroll_y = restore_scroll;
        restore_scroll = 0;
        clamp_scroll(&state);
        state.highlighted_link = md_document_link_in_view(state.doc, state.scroll_y, view_height);

        char const* title       = basename_of(current);
        int         scroll_step = (int)(style.base_size * 1.4f);
        int         page_step   = view_height - PAGE_OVERLAP;
        if (page_step < scroll_step) {
            page_step = scroll_step;
        }

        bool redraw = true;
        bool done   = false;  // Leave the viewer entirely.
        bool follow = false;  // Open `current`, which now holds a new path.

        while (!done && !follow) {
            if (redraw) {
                draw_frame(buffer, theme, &state, title, header_height);
                redraw = false;
            }

            bsp_input_event_t event;
            if (xQueueReceive(input_event_queue, &event, pdMS_TO_TICKS(1000)) != pdTRUE) {
                // Nothing happened for a second; redraw so the header clock
                // keeps ticking.
                redraw = true;
                continue;
            }
            if (event.type != INPUT_EVENT_TYPE_NAVIGATION || !event.args_navigation.state) {
                continue;
            }

            int scroll_by = 0;
            switch (event.args_navigation.key) {
                case BSP_INPUT_NAVIGATION_KEY_UP:
                    scroll_by = -scroll_step;
                    break;
                case BSP_INPUT_NAVIGATION_KEY_DOWN:
                    scroll_by = scroll_step;
                    break;
                case BSP_INPUT_NAVIGATION_KEY_PGUP:
                    scroll_by = -page_step;
                    break;
                case BSP_INPUT_NAVIGATION_KEY_PGDN:
                case BSP_INPUT_NAVIGATION_KEY_SPACE_L:
                case BSP_INPUT_NAVIGATION_KEY_SPACE_M:
                case BSP_INPUT_NAVIGATION_KEY_SPACE_R:
                    scroll_by = page_step;
                    break;

                case BSP_INPUT_NAVIGATION_KEY_HOME:
                    state.scroll_y         = 0;
                    state.highlighted_link = md_document_link_in_view(state.doc, state.scroll_y, view_height);
                    redraw                 = true;
                    break;
                case BSP_INPUT_NAVIGATION_KEY_END:
                    state.scroll_y         = state.max_scroll;
                    state.highlighted_link = md_document_link_in_view(state.doc, state.scroll_y, view_height);
                    redraw                 = true;
                    break;

                // Step through the links in document order rather than
                // whichever one happens to be near the middle of the view.
                case BSP_INPUT_NAVIGATION_KEY_LEFT:
                case BSP_INPUT_NAVIGATION_KEY_RIGHT: {
                    int direction          = event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_RIGHT ? 1 : -1;
                    state.highlighted_link = md_document_link_step(state.doc, state.highlighted_link, direction);
                    scroll_to_link(&state);
                    redraw = true;
                    break;
                }

                case BSP_INPUT_NAVIGATION_KEY_RETURN:
                case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_A:
                case BSP_INPUT_NAVIGATION_KEY_JOYSTICK_PRESS: {
                    if (state.highlighted_link < 0) {
                        break;
                    }
                    md_link_t const* link = md_document_link(state.doc, (size_t)state.highlighted_link);
                    if (!link) {
                        break;
                    }
                    ESP_LOGI(TAG, "Opening link: %s", link->href);
                    char next_path[VIEWER_PATH_MAX];
                    if (follow_link(state.doc, link->href, next_path, sizeof(next_path))) {
                        if (depth >= MAX_DEPTH) {
                            message_dialog(get_icon(ICON_ERROR), "Too many documents",
                                           "You have followed links too deep to open another document.", "OK");
                        } else {
                            snprintf(history[depth], sizeof(history[depth]), "%s", current);
                            history_scroll[depth] = state.scroll_y;
                            depth++;
                            snprintf(current, sizeof(current), "%s", next_path);
                            follow = true;
                        }
                    }
                    redraw = true;
                    break;
                }

                case BSP_INPUT_NAVIGATION_KEY_ESC:
                case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_B:
                case BSP_INPUT_NAVIGATION_KEY_BACKSPACE:
                    if (depth > 0) {
                        depth--;
                        snprintf(current, sizeof(current), "%s", history[depth]);
                        restore_scroll = history_scroll[depth];
                        follow         = true;
                    } else {
                        done = true;
                    }
                    break;

                default:
                    break;
            }

            if (scroll_by != 0) {
                state.scroll_y += scroll_by;
                clamp_scroll(&state);
                state.highlighted_link = md_document_link_in_view(state.doc, state.scroll_y, view_height);
                redraw                 = true;
            }
        }

        md_document_free(state.doc);
        if (done) {
            return;
        }
    }
}
