idf_component_register(
	SRCS
		"main.c"
		"common/display.c"
		"common/theme.c"
		"common/device.c"
		"icons.c"
		"message_dialog.c"
		"chakrapetchmedium.c"
		"monofont.c"
		"markdown.c"
		"md_viewer.c"
		"file_picker.c"
		"sdcard.c"
	PRIV_REQUIRES
		esp_lcd
		fatfs
		nvs_flash
		badge-bsp
		gui
		pax-codecs
		esp_driver_sdmmc
		sdmmc
		vfs
	INCLUDE_DIRS
		"."
)

idf_build_set_property(COMPILE_OPTIONS "-Wno-error=unused-variable" APPEND)
idf_build_set_property(COMPILE_OPTIONS "-Wno-error=unused-const-variable" APPEND)
