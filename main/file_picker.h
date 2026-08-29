#pragma once

// Simple browser for picking a Markdown file off the badge's filesystems.
// Only directories and *.md / *.markdown files are listed, so the user can't
// get lost in unrelated content.

#include <stdbool.h>
#include <stddef.h>

#define FILE_PICKER_PATH_MAX 256
#define FILE_PICKER_NAME_MAX 128

// Shows a file browser rooted at `roots` (mount points such as "/sd" and
// "/int"; roots that can't be opened are skipped, so an absent SD card
// simply doesn't show up). Returns true and writes the chosen file's full
// path into `out_path` when the user picks one, false when they back out.
bool file_picker_run(char const* const* roots, size_t root_count, char* out_path, size_t out_size);
