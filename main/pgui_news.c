#include "pgui_news.h"

#include "bsp/input.h"
#include "common/display.h"
#include "common/theme.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "icons.h"
#include "markdown.h"
#include "message_dialog.h"
#include "pax_gfx.h"
#include "pax_text.h"
#include "chakrapetchmedium.h"

static char const TAG[] = "pgui_news";

#define MARKDOWN_PATH   "/sd/data/test.md"
#define SCROLLBAR_WIDTH 6
#define CONTENT_MARGIN  10
// Vertical breathing room between the content viewport and the header's/
// footer's separator lines, so scrolled content (images especially) never
// looks like it's touching or clipping into them.
#define CONTENT_VPAD 6

// Full redraw: header/footer/background (same chrome as home.c's render()
// and pgui_home.c's draw_frame()), plus the markdown content viewport and
// its scrollbar. scroll_y/highlighted_link are the caller's persistent
// state - re-applied every call so a redraw always reflects the current
// scroll position without needing a relayout.
static void draw_frame(
    pax_buf_t* buffer, gui_theme_t* old_theme, md_document_t* doc, int header_height, int footer_height,
    int scroll_y, ptrdiff_t highlighted_link
) {
    gui_element_icontext_t header_left[] = {{get_icon(ICON_INFO), "News"}};
    gui_element_icontext_t footer_left[] = {
        {get_icon(ICON_F2), "Tools"},
        {get_icon(ICON_F3), "Information"},
        {get_icon(ICON_F5), "Settings"},
        {get_icon(ICON_F6), "USB mode"},
    };
    gui_element_icontext_t footer_right[]
        = {{NULL, "\xE2\x86\x91 / \xE2\x86\x93 Scroll | \xE2\x8F\x8E Open link"}};

    render_base_screen_statusbar(
        buffer, old_theme, true, true, true, header_left, 1, footer_left, 4, footer_right, 1
    );

    pax_vec2i gfx_size    = {(int)pax_buf_get_width(buffer), (int)pax_buf_get_height(buffer)};
    int       content_top = header_height + CONTENT_VPAD;
    int       view_height = gfx_size.y - header_height - footer_height - 2 * CONTENT_VPAD;
    int       content_x   = CONTENT_MARGIN;

    pax_recti prev_clip = pax_get_clip(buffer);
    pax_set_clip(buffer, (pax_recti){0, content_top, gfx_size.x, view_height});

    if (doc) {
        md_document_draw(
            doc, buffer, content_x, content_top, scroll_y, view_height, old_theme->palette.color_highlight_primary,
            highlighted_link
        );

        int content_height = md_document_height(doc);
        if (content_height > view_height) {
            int track_x = gfx_size.x - CONTENT_MARGIN - SCROLLBAR_WIDTH;
            pax_simple_rect(
                buffer, pax_col_argb(60, 0, 0, 0), track_x, content_top, SCROLLBAR_WIDTH, view_height
            );
            int thumb_h = view_height * view_height / content_height;
            if (thumb_h < 16) {
                thumb_h = 16;
            }
            int max_scroll = content_height - view_height;
            int thumb_y    = content_top + (max_scroll > 0 ? (view_height - thumb_h) * scroll_y / max_scroll : 0);
            pax_simple_rect(
                buffer, old_theme->palette.color_highlight_primary, track_x, thumb_y, SCROLLBAR_WIDTH, thumb_h
            );
        }
    }

    pax_set_clip(buffer, prev_clip);
    display_blit_buffer(buffer);
}

void menu_news(void) {
    pax_buf_t*    buffer            = display_get_buffer();
    QueueHandle_t input_event_queue = NULL;
    ESP_ERROR_CHECK(bsp_input_get_queue(&input_event_queue));

    gui_theme_t* old_theme     = get_theme();
    int          header_height = old_theme->header.height + old_theme->header.vertical_margin * 2;
    int          footer_height = old_theme->footer.height + old_theme->footer.vertical_margin * 2;

    pax_vec2i gfx_size      = {(int)pax_buf_get_width(buffer), (int)pax_buf_get_height(buffer)};
    int       view_height   = gfx_size.y - header_height - footer_height - 2 * CONTENT_VPAD;
    int       content_width = gfx_size.x - CONTENT_MARGIN * 2 - SCROLLBAR_WIDTH;

    md_style_t style = {
        .font                = &chakrapetchmedium,
        .font_mono           = pax_font_sky_mono,
        .base_size           = 16,
        .fg_col              = old_theme->palette.color_foreground,
        .muted_col           = pax_col_lerp(140, old_theme->palette.color_foreground, old_theme->palette.color_background),
        .link_col            = old_theme->palette.color_highlight_tertiary,
        .code_bg_col         = old_theme->palette.color_active_background,
        .table_header_bg_col = old_theme->palette.color_active_background,
    };

    md_document_t* doc = md_document_load(MARKDOWN_PATH, content_width, &style);
    if (!doc) {
        ESP_LOGE(TAG, "Failed to load %s", MARKDOWN_PATH);
    }

    int       scroll_y         = 0;
    int       max_scroll       = 0;
    ptrdiff_t highlighted_link = -1;
    if (doc) {
        max_scroll       = md_document_height(doc) - view_height;
        if (max_scroll < 0) {
            max_scroll = 0;
        }
        highlighted_link = md_document_link_in_view(doc, scroll_y, view_height);
    }

    int scroll_step = (int)(style.base_size * 1.4f);

    draw_frame(buffer, old_theme, doc, header_height, footer_height, scroll_y, highlighted_link);

    while (1) {
        bsp_input_event_t event;
        if (xQueueReceive(input_event_queue, &event, pdMS_TO_TICKS(1000)) != pdTRUE) {
            // Nothing happened for a second; redraw so the header clock
            // keeps ticking, same as home.c's menu_home() does.
            draw_frame(buffer, old_theme, doc, header_height, footer_height, scroll_y, highlighted_link);
            continue;
        }

        if (event.type != INPUT_EVENT_TYPE_NAVIGATION || !event.args_navigation.state) {
            continue;
        }

        switch (event.args_navigation.key) {
            case BSP_INPUT_NAVIGATION_KEY_UP:
                scroll_y -= scroll_step;
                if (scroll_y < 0) {
                    scroll_y = 0;
                }
                if (doc) {
                    highlighted_link = md_document_link_in_view(doc, scroll_y, view_height);
                }
                draw_frame(buffer, old_theme, doc, header_height, footer_height, scroll_y, highlighted_link);
                break;

            case BSP_INPUT_NAVIGATION_KEY_DOWN:
                scroll_y += scroll_step;
                if (scroll_y > max_scroll) {
                    scroll_y = max_scroll;
                }
                if (doc) {
                    highlighted_link = md_document_link_in_view(doc, scroll_y, view_height);
                }
                draw_frame(buffer, old_theme, doc, header_height, footer_height, scroll_y, highlighted_link);
                break;

            case BSP_INPUT_NAVIGATION_KEY_RETURN:
            case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_A:
            case BSP_INPUT_NAVIGATION_KEY_JOYSTICK_PRESS:
                if (doc && highlighted_link >= 0) {
                    md_link_t const* link = md_document_link(doc, (size_t)highlighted_link);
                    if (link) {
                        ESP_LOGI(TAG, "Link clicked: %s", link->href);
                    }
                }
                break;

            case BSP_INPUT_NAVIGATION_KEY_ESC:
            case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_B:
                if (doc) {
                    md_document_free(doc);
                }
                return;

            default:
                break;
        }
    }
}
