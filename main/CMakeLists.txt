idf_build_get_property(idf_target IDF_TARGET)
if("${idf_target}" STREQUAL "esp32p4")
list(APPEND extra_requires esp-hosted-tanmatsu)
endif()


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
		bt
		badge-bsp
		tanmatsu-wifi
		gui
		pax-codecs
		esp_driver_sdmmc
		sdmmc
		${extra_requires}
	INCLUDE_DIRS
		"."
)

idf_build_set_property(COMPILE_OPTIONS "-Wno-error=unused-variable" APPEND)
idf_build_set_property(COMPILE_OPTIONS "-Wno-error=unused-const-variable" APPEND)
