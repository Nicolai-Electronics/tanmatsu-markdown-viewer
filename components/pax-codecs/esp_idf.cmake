idf_component_register(
	SRCS
	"src/pax_codecs.c"
	"libspng/spng/spng.c"
	INCLUDE_DIRS "include" "libspng/spng" "zlib"
	REQUIRES pax-gfx esp_rom
)

# Build static library, do not build test executables.
option(BUILD_SHARED_LIBS OFF)
option(BUILD_TESTING OFF)

# Import libraries.
add_subdirectory(zlib)

# Upstream zlib uses K&R-style function definitions and switch fallthroughs;
# ESP-IDF's global -Werror turns these into build failures.
target_compile_options(zlib PRIVATE -Wno-error=old-style-definition -Wno-error=implicit-fallthrough)
target_compile_options(zlibstatic PRIVATE -Wno-error=old-style-definition -Wno-error=implicit-fallthrough)

# Link libraries to component.
target_link_libraries(${COMPONENT_LIB} PUBLIC zlib)
