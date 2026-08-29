#pragma once

// Full-screen Markdown reader: scrolls one document, moves between the
// links in it and follows the ones that point at another local Markdown
// file (keeping a back stack). Returns when the user leaves the document
// they started in.
void md_viewer_run(char const* path);
