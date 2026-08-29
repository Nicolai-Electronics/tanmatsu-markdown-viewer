#include "file_picker.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "bsp/input.h"
#include "common/display.h"
#include "common/theme.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "gui_menu.h"
#include "icons.h"
#include "message_dialog.h"
#include "pax_gfx.h"

static char const TAG[] = "file_picker";

// The menu occupies everything between the header and the footer, inset by
// the theme's own menu margins.
static pax_vec2_t menu_area(pax_buf_t* buffer, gui_theme_t* theme) {
    int header_height = theme->header.height + theme->header.vertical_margin * 2;
    int footer_height = theme->footer.height + theme->footer.vertical_margin * 2;
    return (pax_vec2_t){
        .x0 = theme->menu.horizontal_margin + theme->menu.horizontal_padding,
        .y0 = header_height + theme->menu.vertical_margin + theme->menu.vertical_padding,
        .x1 = pax_buf_get_width(buffer) - theme->menu.horizontal_margin - theme->menu.horizontal_padding,
        .y1 = pax_buf_get_height(buffer) - footer_height - theme->menu.vertical_margin - theme->menu.vertical_padding,
    };
}

#define MAX_ENTRIES 128

typedef struct {
    char name[FILE_PICKER_NAME_MAX];
    bool is_dir;
} fp_entry_t;

// Joins "dir" and "name" into out. Returns false (leaving out untouched) if
// the result wouldn't fit, so an over-long path is skipped rather than
// silently truncated into a different one. `out` may be `dir`, which is how
// the browser descends into a directory in place.
static bool join_path(char* out, size_t out_size, char const* dir, char const* name) {
    size_t dir_len  = strlen(dir);
    size_t name_len = strlen(name);
    if (dir_len + 1 + name_len + 1 > out_size) {
        return false;
    }
    if (out != dir) {
        memcpy(out, dir, dir_len);
    }
    out[dir_len] = '/';
    memcpy(out + dir_len + 1, name, name_len);
    out[dir_len + 1 + name_len] = '\0';
    return true;
}

static bool has_markdown_extension(char const* name) {
    char const* dot = strrchr(name, '.');
    if (!dot) {
        return false;
    }
    return strcasecmp(dot, ".md") == 0 || strcasecmp(dot, ".markdown") == 0;
}

static int compare_entries(void const* a, void const* b) {
    fp_entry_t const* ea = a;
    fp_entry_t const* eb = b;
    if (ea->is_dir != eb->is_dir) {
        return ea->is_dir ? -1 : 1;  // Directories first.
    }
    return strcasecmp(ea->name, eb->name);
}

// Fills `entries` with the sub-directories and Markdown files in `dir`.
// Returns the number of entries found, or -1 if the directory can't be read.
static int scan_directory(char const* dir, fp_entry_t* entries, int max_entries) {
    DIR* d = opendir(dir);
    if (!d) {
        ESP_LOGW(TAG, "Failed to open directory %s", dir);
        return -1;
    }
    int            count = 0;
    struct dirent* de;
    while (count < max_entries && (de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') {
            continue;
        }
        size_t name_len = strlen(de->d_name);
        if (name_len >= sizeof(entries[count].name)) {
            continue;  // Nothing we can show usefully.
        }
        bool is_dir = de->d_type == DT_DIR;
        if (de->d_type == DT_UNKNOWN) {
            char        full[FILE_PICKER_PATH_MAX];
            struct stat st;
            if (!join_path(full, sizeof(full), dir, de->d_name)) {
                continue;
            }
            is_dir = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
        }
        if (!is_dir && !has_markdown_extension(de->d_name)) {
            continue;
        }
        memcpy(entries[count].name, de->d_name, name_len + 1);
        entries[count].is_dir = is_dir;
        count++;
    }
    closedir(d);
    qsort(entries, (size_t)count, sizeof(fp_entry_t), compare_entries);
    return count;
}

// Fills `entries` with the roots that exist, so an absent SD card simply
// doesn't show up. Returns the number of entries.
static int scan_roots(char const* const* roots, size_t root_count, fp_entry_t* entries, int max_entries) {
    int count = 0;
    for (size_t i = 0; i < root_count && count < max_entries; i++) {
        DIR* d = opendir(roots[i]);
        if (!d) {
            continue;
        }
        closedir(d);
        snprintf(entries[count].name, sizeof(entries[count].name), "%s", roots[i]);
        entries[count].is_dir = true;
        count++;
    }
    return count;
}

// Drops the last path component ("/sd/docs" -> "/sd", "/sd" -> "").
static void path_up(char* path) {
    char* slash = strrchr(path, '/');
    if (!slash || slash == path) {
        path[0] = '\0';
        return;
    }
    *slash = '\0';
}

bool file_picker_run(char const* const* roots, size_t root_count, char* out_path, size_t out_size) {
    pax_buf_t*    buffer            = display_get_buffer();
    gui_theme_t*  theme             = get_theme();
    QueueHandle_t input_event_queue = NULL;
    ESP_ERROR_CHECK(bsp_input_get_queue(&input_event_queue));

    fp_entry_t* entries = calloc(MAX_ENTRIES, sizeof(fp_entry_t));
    if (!entries) {
        ESP_LOGE(TAG, "Out of memory");
        return false;
    }

    char cwd[FILE_PICKER_PATH_MAX] = {0};  // Empty means "showing the roots".
    bool picked                    = false;
    bool rescan                    = true;
    int  entry_count               = 0;

    menu_t menu;
    menu_initialize(&menu);

    gui_element_icontext_t header[]       = {{get_icon(ICON_FOLDER), "Open Markdown file"}};
    gui_element_icontext_t footer_left[]  = {{get_icon(ICON_ESC), "Back"}};
    gui_element_icontext_t footer_right[] = {{NULL, "\xE2\x86\x91 / \xE2\x86\x93 Select | \xE2\x8F\x8E Open"}};

    bool do_full_render = true;
    while (1) {
        if (rescan) {
            menu_free(&menu);
            menu_initialize(&menu);
            entry_count = (cwd[0] == '\0') ? scan_roots(roots, root_count, entries, MAX_ENTRIES)
                                           : scan_directory(cwd, entries, MAX_ENTRIES);
            if (entry_count < 0) {
                // Unreadable directory: step back out of it.
                path_up(cwd);
                entry_count = 0;
                rescan      = true;
                continue;
            }
            if (cwd[0] != '\0') {
                menu_insert_item_icon(&menu, "..", NULL, NULL, SIZE_MAX, get_icon(ICON_FOLDER));
            }
            for (int i = 0; i < entry_count; i++) {
                menu_insert_item_icon(&menu, entries[i].name, NULL, NULL, SIZE_MAX,
                                      get_icon(entries[i].is_dir ? ICON_FOLDER : ICON_FILE));
            }
            rescan         = false;
            do_full_render = true;
            if (menu_get_length(&menu) == 0) {
                // Say so once per directory rather than on every redraw.
                message_dialog(get_icon(ICON_ERROR), "Nothing to open",
                               "No Markdown files here. Put a .md file on the SD card or internal storage.", "OK");
            }
        }

        render_base_screen_statusbar(buffer, theme, do_full_render, true, do_full_render, header, 1, footer_left, 1,
                                     footer_right, 1);
        menu_render(buffer, &menu, menu_area(buffer, theme), theme, !do_full_render);
        display_blit_buffer(buffer);
        do_full_render = false;

        bsp_input_event_t event;
        if (xQueueReceive(input_event_queue, &event, pdMS_TO_TICKS(1000)) != pdTRUE) {
            continue;  // Redraw so the status bar clock keeps ticking.
        }
        if (event.type != INPUT_EVENT_TYPE_NAVIGATION || !event.args_navigation.state) {
            continue;
        }

        switch (event.args_navigation.key) {
            case BSP_INPUT_NAVIGATION_KEY_UP:
                menu_navigate_previous(&menu);
                break;
            case BSP_INPUT_NAVIGATION_KEY_DOWN:
                menu_navigate_next(&menu);
                break;
            case BSP_INPUT_NAVIGATION_KEY_HOME:
                menu_navigate_to(&menu, 0);
                break;
            case BSP_INPUT_NAVIGATION_KEY_END:
                if (menu_get_length(&menu) > 0) {
                    menu_navigate_to(&menu, menu_get_length(&menu) - 1);
                }
                break;

            case BSP_INPUT_NAVIGATION_KEY_RETURN:
            case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_A:
            case BSP_INPUT_NAVIGATION_KEY_JOYSTICK_PRESS: {
                size_t pos    = menu_get_position(&menu);
                bool   has_up = cwd[0] != '\0';
                if (has_up && pos == 0) {
                    path_up(cwd);
                    rescan = true;
                    break;
                }
                int index = (int)pos - (has_up ? 1 : 0);
                if (index < 0 || index >= entry_count) {
                    break;
                }
                if (entries[index].is_dir) {
                    if (cwd[0] == '\0') {
                        memcpy(cwd, entries[index].name, strlen(entries[index].name) + 1);
                    } else if (!join_path(cwd, sizeof(cwd), cwd, entries[index].name)) {
                        message_dialog(get_icon(ICON_ERROR), "Path too long",
                                       "That directory is nested too deeply to open.", "OK");
                        break;
                    }
                    rescan = true;
                } else if (join_path(out_path, out_size, cwd, entries[index].name)) {
                    picked = true;
                } else {
                    message_dialog(get_icon(ICON_ERROR), "Path too long", "That file's path is too long to open.",
                                   "OK");
                }
                break;
            }

            case BSP_INPUT_NAVIGATION_KEY_ESC:
            case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_B:
                if (cwd[0] != '\0') {
                    path_up(cwd);
                    rescan = true;
                    break;
                }
                menu_free(&menu);
                free(entries);
                return false;

            default:
                break;
        }

        if (picked) {
            menu_free(&menu);
            free(entries);
            return true;
        }
    }
}
