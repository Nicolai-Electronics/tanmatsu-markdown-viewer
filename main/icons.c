#include "icons.h"
#include <stdlib.h>
#include "bsp/power.h"
#include "common/theme.h"
#include "esp_log.h"
#include "message_dialog.h"
#include "pax_codecs.h"
#include "pax_gfx.h"

static char const TAG[] = "icons";

#define ICON_WIDTH        32
#define ICON_HEIGHT       32
#define ICON_BUFFER_SIZE  (ICON_WIDTH * ICON_HEIGHT * 4)  // 4 bytes per pixel (ARGB8888)
#define ICON_COLOR_FORMAT PAX_BUF_32_8888ARGB

#define ICON_BASE_PATH "/sd/data/icons"
#define ICON_EXT       ".png"

char icon_suffix[64] = "_f_r_black_32";

static const char* icon_paths[] = {
    // Keyboard keys (these are custom icons)
    [ICON_ESC] = "esc",
    [ICON_F1]  = "f1",
    [ICON_F2]  = "f2",
    [ICON_F3]  = "f3",
    [ICON_F4]  = "f4",
    [ICON_F5]  = "f5",
    [ICON_F6]  = "f6",

    // Battery
    [ICON_BATTERY_0]       = "battery_android_0",
    [ICON_BATTERY_1]       = "battery_android_1",
    [ICON_BATTERY_2]       = "battery_android_2",
    [ICON_BATTERY_3]       = "battery_android_3",
    [ICON_BATTERY_4]       = "battery_android_4",
    [ICON_BATTERY_5]       = "battery_android_5",
    [ICON_BATTERY_6]       = "battery_android_6",
    [ICON_BATTERY_FULL]    = "battery_android_full",
    [ICON_BATTERY_BOLT]    = "battery_android_bolt",
    [ICON_BATTERY_ALERT]   = "battery_android_alert",
    [ICON_BATTERY_UNKNOWN] = "battery_android_question",

    // WiFi
    [ICON_WIFI]         = "wifi",
    [ICON_WIFI_OFF]     = "signal_wifi_off",
    [ICON_WIFI_0_BAR]   = "signal_wifi_0_bar",
    [ICON_WIFI_1_BAR]   = "network_wifi_1_bar",
    [ICON_WIFI_2_BAR]   = "network_wifi_2_bar",
    [ICON_WIFI_3_BAR]   = "network_wifi_3_bar",
    [ICON_WIFI_4_BAR]   = "signal_wifi_4_bar",
    [ICON_WIFI_ERROR]   = "signal_wifi_off",
    [ICON_WIFI_UNKNOWN] = "signal_wifi_statusbar_not_connected",

    [ICON_EXTENSION]           = "extension",
    [ICON_HOME]                = "home",
    [ICON_APPS]                = "apps",
    [ICON_STOREFRONT]          = "storefront",
    [ICON_BADGE]               = "badge",
    [ICON_BUG_REPORT]          = "bug_report",
    [ICON_SYSTEM_UPDATE]       = "system_update_alt",
    [ICON_SETTINGS]            = "settings",
    [ICON_INFO]                = "info",
    [ICON_USB]                 = "usb",
    [ICON_SD_CARD]             = "sd_card",
    [ICON_SD_CARD_ALERT]       = "sd_card_alert",
    [ICON_HEADPHONES]          = "headphones",
    [ICON_VOLUME_UP]           = "volume_up",
    [ICON_VOLUME_DOWN]         = "volume_down",
    [ICON_SPEAKER]             = "speaker",
    [ICON_BLUETOOTH]           = "bluetooth",
    [ICON_BLUETOOTH_SEARCHING] = "bluetooth_searching",
    [ICON_BLUETOOTH_CONNECTED] = "bluetooth_connected",
    [ICON_BLUETOOTH_DISABLED]  = "bluetooth_disabled",
    [ICON_RELEASE_ALERT]       = "new_releases",
    [ICON_DOWNLOADING]         = "downloading",
    [ICON_HELP]                = "help",
    [ICON_CLOCK]               = "schedule",
    [ICON_LANGUAGE]            = "language",
    [ICON_GLOBE]               = "globe",
    [ICON_GLOBE_LOCATION]      = "globe_location_pin",
    [ICON_APP]                 = "exit_to_app",
    [ICON_ERROR]               = "error",
    [ICON_BRIGHTNESS]          = "brightness_5",
    [ICON_CHAT]                = "chat",
    [ICON_CONTACT]             = "person",
    [ICON_DATABASE]            = "storage",
    [ICON_FILE]                = "description",
    [ICON_FOLDER]              = "folder",
    [ICON_IMAGE]               = "image",
    [ICON_LOCATION_OFF]        = "location_off",
    [ICON_LOCATION_ON]         = "location_on",
    [ICON_MAIL]                = "mail",
    [ICON_MAP]                 = "map",
    [ICON_COLORS]              = "colors",
    [ICON_SEND]                = "send",
    [ICON_WORKSPACES]          = "workspaces",
    [ICON_MENU]                = "menu",
    [ICON_FAVORITE]            = "favorite",
};

pax_buf_t icons[ICON_LAST] = {0};
bool      icons_missing    = false;

void get_icon_path(icon_t icon, char* out_path, size_t max_path_len) {
    const char* icon_path = icon_paths[icon];
    if (icon_path == NULL) {
        ESP_LOGE(TAG, "Icon path is NULL for %u", icon);
        memset(out_path, 0, max_path_len);
    } else if (icon_path[0] == '/') {
        // Absolute path, use as is
        snprintf(out_path, max_path_len, "%s", icon_path);
    } else {
        // Relative path, prepend base path
        snprintf(out_path, max_path_len, ICON_BASE_PATH "/%s" ICON_EXT, icon_path);
    }
}

void load_icons(void) {
    for (int i = 0; i < ICON_LAST; i++) {
        char path[512] = {0};
        get_icon_path(i, path, sizeof(path));
        FILE* fd = fopen(path, "rb");
        if (fd == NULL) {
            ESP_LOGE(TAG, "Failed to open icon file %s", path);
            icons_missing = true;
            continue;
        }
        void* buffer = calloc(1, ICON_BUFFER_SIZE);
        if (buffer == NULL) {
            ESP_LOGE(TAG, "Failed to allocate memory for icon %s", path);
            fclose(fd);
            icons_missing = true;
            continue;
        }
        pax_buf_init(&icons[i], buffer, ICON_WIDTH, ICON_HEIGHT, ICON_COLOR_FORMAT);
        if (!pax_insert_png_fd(&icons[i], fd, 0, 0, 0)) {
            pax_buf_destroy(&icons[i]);
            free(buffer);
            memset(&icons[i], 0, sizeof(pax_buf_t));
            ESP_LOGE(TAG, "Failed to decode icon file %s", icon_paths[i]);
            icons_missing = true;
        }
        fclose(fd);
    }
}

void unload_icons(void) {
    for (int i = 0; i < ICON_LAST; i++) {
        if (pax_buf_get_width(&icons[i]) == 0 || pax_buf_get_height(&icons[i]) == 0) {
            continue;  // Not loaded, skip
        }
        uint8_t* buffer = (uint8_t*)pax_buf_get_pixels(&icons[i]);
        pax_buf_destroy(&icons[i]);
        free(buffer);
        memset(&icons[i], 0, sizeof(pax_buf_t));
    }
}

pax_buf_t* get_icon(icon_t icon) {
    if (icon < 0 || icon >= ICON_LAST) {
        ESP_LOGE(TAG, "Invalid icon index %d", icon);
        return NULL;
    }
    return &icons[icon];
}

bool get_icons_missing(void) {
    return icons_missing;
}
