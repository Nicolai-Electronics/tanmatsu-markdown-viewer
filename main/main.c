#include <stdio.h>
#include "bsp/device.h"
#include "bsp/display.h"
#include "bsp/input.h"
#include "bsp/led.h"
#include "bsp/power.h"
#include "common/display.h"
#include "common/theme.h"
#include "custom_certificates.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_types.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "hal/lcd_types.h"
#include "icons.h"
#include "nvs_flash.h"
#include "pax_fonts.h"
#include "pax_gfx.h"
#include "pax_text.h"
#include "pax_types.h"
#include "pgui_news.h"
#include "portmacro.h"
#include "sdcard.h"
#include "wifi_connection.h"
#include "wifi_remote.h"

// Constants
static char const TAG[] = "main";

#if defined(CONFIG_BSP_TARGET_KAMI)
#define BLACK 0
#define WHITE 1
#define RED   2
#else
#define BLACK 0xFF000000
#define WHITE 0xFFFFFFFF
#define RED   0xFFFF0000
#endif

// Global variables
static QueueHandle_t input_event_queue = NULL;
static wl_handle_t   wl_handle         = WL_INVALID_HANDLE;

static void display_message(const char* message) {
    pax_buf_t* fb = display_get_buffer();
    if (pax_buf_get_width(fb) > 0) {
        pax_background(fb, BLACK);
        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 0, message);
        display_blit_buffer(fb);
    } else {
        ESP_LOGI(TAG, "Message: %s", message);
    }
}

void app_main(void) {
    // Start the GPIO interrupt service
    gpio_install_isr_service(0);

    // Initialize the Non Volatile Storage partition
    esp_err_t res = nvs_flash_init();
    if (res == ESP_ERR_NVS_NO_FREE_PAGES || res == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        res = nvs_flash_erase();
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Failed to erase NVS flash: %d", res);
            return;
        }
        res = nvs_flash_init();
    }
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize NVS flash: %d", res);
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
        ESP_LOGE(TAG, "Failed to initialize BSP: %d", res);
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
    if (res != ESP_ERR_NOT_SUPPORTED) {
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize display: %d", res);
            return;
        }
    } else {
        ESP_LOGI(TAG, "This board has no display support");
    }

    // Initialize the GUI theme and load status bar/menu icons
    theme_initialize();
    load_icons();

    // Get input event queue from BSP
    ESP_ERROR_CHECK(bsp_input_get_queue(&input_event_queue));

    // LEDs
    bsp_led_set_pixel(0, 0xFF0000);  // Red
    bsp_led_set_pixel(1, 0x00FF00);  // Green
    bsp_led_set_pixel(2, 0x0000FF);  // Blue
    bsp_led_set_pixel(3, 0xFFFF00);  // Yellow
    bsp_led_set_pixel(4, 0x00FFFF);  // Magenta
    bsp_led_set_pixel(5, 0xFF00FF);  // Cyan
    bsp_led_send();                  // Send data to the coprocessor
    bsp_led_set_mode(false);         // Take control over all LEDs by disabling automatic mode

    // Start WiFi stack (if your app does not require WiFi or BLE you can remove this section)
    pax_buf_t* fb = display_get_buffer();
    pax_background(fb, BLACK);
    pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 0, "Connecting to radio...");
    display_blit_buffer(fb);

    if (wifi_remote_initialize() == ESP_OK) {
        display_message("Starting WiFi stack...");
        wifi_connection_init_stack();  // Start the Espressif WiFi stack

        display_message("Connecting to WiFi network...");

        if (wifi_connect_try_all() == ESP_OK) {
            display_message("Successfully connected to WiFi network");
        } else {
            display_message("Failed to connect to WiFi network");
        }
    } else {
        bsp_power_set_radio_state(BSP_POWER_RADIO_STATE_OFF);
        ESP_LOGE(TAG, "WiFi radio not responding, WiFi not available");
        display_message("WiFi radio unavailable");
    }

    vTaskDelay(pdMS_TO_TICKS(500));

    // Main section of the app

    // This example shows how to read from the BSP event queue to read input events

    // If you want to run something at an interval in this same main thread you can replace portMAX_DELAY with an amount
    // of ticks to wait, for example pdMS_TO_TICKS(1000)

    res = sd_mount();
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to mount SD card: %d", res);
    }

    menu_news();

    display_message("Welcome! Press any key to trigger an event.");

    while (1) {
        bsp_input_event_t event;
        if (xQueueReceive(input_event_queue, &event, portMAX_DELAY) == pdTRUE) {
            switch (event.type) {
                case INPUT_EVENT_TYPE_KEYBOARD: {
                    if (event.args_keyboard.ascii != '\b' ||
                        event.args_keyboard.ascii != '\t') {  // Ignore backspace & tab keyboard events
                        if (pax_buf_get_height(fb) <= 128) {
                            char text[64];
                            snprintf(text, sizeof(text), "%c %s M=%02" PRIx32, event.args_keyboard.ascii,
                                     event.args_keyboard.utf8, event.args_keyboard.modifiers);
                            display_message(text);
                        } else {
                            ESP_LOGI(TAG, "Keyboard event %c (%02x) %s", event.args_keyboard.ascii,
                                     (uint8_t)event.args_keyboard.ascii, event.args_keyboard.utf8);
                            if (pax_buf_get_width(fb) > 0) {
                                pax_simple_rect(fb, BLACK, 0, 0, pax_buf_get_width(fb), 72);
                                pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 0, "Keyboard event");
                                char text[64];
                                snprintf(text, sizeof(text), "ASCII:     %c (0x%02x)", event.args_keyboard.ascii,
                                         (uint8_t)event.args_keyboard.ascii);
                                pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 18, text);
                                snprintf(text, sizeof(text), "UTF-8:     %s", event.args_keyboard.utf8);
                                pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 36, text);
                                snprintf(text, sizeof(text), "Modifiers: 0x%0" PRIX32, event.args_keyboard.modifiers);
                                pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 54, text);
                                display_blit_buffer(fb);
                            }
                        }
                    }
                    break;
                }
                case INPUT_EVENT_TYPE_NAVIGATION: {
                    ESP_LOGI(TAG, "Navigation event %0" PRIX32 ": %s", (uint32_t)event.args_navigation.key,
                             event.args_navigation.state ? "pressed" : "released");

                    if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_F1) {
                        bsp_device_restart_to_launcher();
                    }
                    if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_F2) {
                        bsp_input_set_backlight_brightness(0);
                    }
                    if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_F3) {
                        bsp_input_set_backlight_brightness(100);
                    }

                    if (pax_buf_get_height(fb) <= 128) {
                        char text[64];
                        snprintf(text, sizeof(text), "%02" PRIx32 " %s M=%02" PRIx32,
                                 (uint32_t)event.args_navigation.key, event.args_navigation.state ? "P" : "R",
                                 event.args_navigation.modifiers);
                        display_message(text);
                    } else {
                        pax_simple_rect(fb, BLACK, 0, 100, pax_buf_get_width(fb), 72);
                        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 100 + 0, "Navigation event");
                        char text[64];
                        snprintf(text, sizeof(text), "Key:       0x%0" PRIX32, (uint32_t)event.args_navigation.key);
                        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 100 + 18, text);
                        snprintf(text, sizeof(text), "State:     %s",
                                 event.args_navigation.state ? "pressed" : "released");
                        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 100 + 36, text);
                        snprintf(text, sizeof(text), "Modifiers: 0x%0" PRIX32, event.args_navigation.modifiers);
                        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 100 + 54, text);
                        display_blit_buffer(fb);
                    }
                    break;
                }
                case INPUT_EVENT_TYPE_ACTION: {
                    ESP_LOGI(TAG, "Action event 0x%0" PRIX32 ": %s", (uint32_t)event.args_action.type,
                             event.args_action.state ? "yes" : "no");
                    if (pax_buf_get_height(fb) <= 128) {
                        char text[64];
                        snprintf(text, sizeof(text), "%02" PRIx32 " %s" PRIx32, (uint32_t)event.args_action.type,
                                 event.args_action.state ? "Y" : "N");
                        display_message(text);
                    } else {
                        pax_simple_rect(fb, BLACK, 0, 200 + 0, pax_buf_get_width(fb), 72);
                        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 200 + 0, "Action event");
                        char text[64];
                        snprintf(text, sizeof(text), "Type:      0x%0" PRIX32, (uint32_t)event.args_action.type);
                        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 200 + 36, text);
                        snprintf(text, sizeof(text), "State:     %s", event.args_action.state ? "yes" : "no");
                        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 200 + 54, text);
                        display_blit_buffer(fb);
                    }
                    break;
                }
                case INPUT_EVENT_TYPE_SCANCODE: {
                    ESP_LOGI(TAG, "Scancode event 0x%0" PRIX32, (uint32_t)event.args_scancode.scancode);
                    if (pax_buf_get_width(fb) > 0) {
                        pax_simple_rect(fb, BLACK, 0, 300 + 0, pax_buf_get_width(fb), 72);
                        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 300 + 0, "Scancode event");
                        char text[64];
                        snprintf(text, sizeof(text), "Scancode:  0x%0" PRIX32, (uint32_t)event.args_scancode.scancode);
                        pax_draw_text(fb, WHITE, pax_font_sky_mono, 16, 0, 300 + 36, text);
                        display_blit_buffer(fb);
                    }
                    break;
                }
                default:
                    break;
            }
        }
    }
}
