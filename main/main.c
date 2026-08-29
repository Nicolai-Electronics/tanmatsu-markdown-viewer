// Tanmatsu Markdown viewer: pick a .md file off the badge's filesystems and
// read it on the screen. Everything is read locally, so the radio stays off.

#include <stdio.h>
#include "bsp/device.h"
#include "bsp/display.h"
#include "bsp/input.h"
#include "bsp/power.h"
#include "common/display.h"
#include "common/theme.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "file_picker.h"
#include "icons.h"
#include "md_viewer.h"
#include "message_dialog.h"
#include "nvs_flash.h"
#include "pax_gfx.h"
#include "sdcard.h"

static char const TAG[] = "main";

// Filesystems the file picker offers: the SD card first, then the internal
// FAT partition. A root that isn't mounted is skipped by the picker.
static char const* const FILE_ROOTS[] = {"/sd", "/int"};

static wl_handle_t wl_handle = WL_INVALID_HANDLE;

void app_main(void) {
    // Start the GPIO interrupt service
    gpio_install_isr_service(0);

    // Initialize the Non Volatile Storage partition
    esp_err_t res = nvs_flash_init();
    if (res == ESP_ERR_NVS_NO_FREE_PAGES || res == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        res = nvs_flash_erase();
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Failed to erase NVS flash: %s", esp_err_to_name(res));
            return;
        }
        res = nvs_flash_init();
    }
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize NVS flash: %s", esp_err_to_name(res));
        return;
    }

    // Initialize the Board Support Package
    const bsp_configuration_t bsp_configuration = {
        .display =
            {
                .requested_color_format = BSP_DISPLAY_COLOR_FORMAT_24_888RGB,
                .num_fbs                = 1,
            },
    };
    res = bsp_device_initialize(&bsp_configuration);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize BSP: %s", esp_err_to_name(res));
        return;
    }

    // Initialize filesystems
    esp_vfs_fat_mount_config_t fat_mount_config = {
        .format_if_mount_failed   = false,
        .max_files                = 10,
        .allocation_unit_size     = CONFIG_WL_SECTOR_SIZE,
        .disk_status_check_enable = false,
        .use_one_fat              = false,
    };

    res = esp_vfs_fat_spiflash_mount_rw_wl("/int", "locfd", &fat_mount_config, &wl_handle);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to mount FAT filesystem: %s", esp_err_to_name(res));
    }

    // Initialize the display framebuffer
    res = display_init();
    if (res == ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGE(TAG, "This board has no display; the Markdown viewer needs one");
        return;
    }
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize display: %s", esp_err_to_name(res));
        return;
    }

    // Initialize the GUI theme and load status bar/menu icons
    theme_initialize();
    load_icons();

    // Nothing here talks to the network, so save the power the radio costs.
    bsp_power_set_radio_state(BSP_POWER_RADIO_STATE_OFF);

    startup_dialog("Looking for documents...");

    res = sd_mount();
    if (res != ESP_OK) {
        ESP_LOGW(TAG, "No SD card mounted: %s", esp_err_to_name(res));
    }

    // Pick a document, read it, come back to the picker when it's closed.
    // Backing out of the picker itself returns to the launcher.
    while (1) {
        char path[FILE_PICKER_PATH_MAX];
        if (!file_picker_run(FILE_ROOTS, sizeof(FILE_ROOTS) / sizeof(FILE_ROOTS[0]), path, sizeof(path))) {
            break;
        }
        ESP_LOGI(TAG, "Opening %s", path);
        md_viewer_run(path);
    }

    sd_unmount();
    bsp_device_restart_to_launcher();
}
