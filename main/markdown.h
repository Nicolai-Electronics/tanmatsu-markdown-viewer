#pragma once

// Generic Markdown loader/layout/renderer built on pax-gfx. Not tied to any
// particular screen: give it a file path and a content width, get back a
// laid-out document you can draw a scrollable slice of and query for links.
//
// Supports ATX and setext headers, paragraphs with nested inline
// emphasis/strikethrough/code/links, fenced and indented code blocks,
// nested block quotes, nested unordered/ordered lists, horizontal rules,
// standalone and inline images, and tables (with column alignment). It's a
// pragmatic subset of Markdown/CommonMark, not a full implementation - see
// the comment at the top of markdown.c for the known gaps.
//
// The Markdown file and any local image resources it references are read
// with fopen(), resolved relative to the Markdown file's own directory.

#include <stddef.h>
#include <stdint.h>
#include "pax_gfx.h"

typedef struct {
    pax_font_t const* font;         // Proportional font, used for everything but code.
    pax_font_t const* font_mono;    // Monospace font, used for inline/fenced code.
    float             base_size;    // Body text size in pixels; headings scale up from this.
    pax_col_t         fg_col;       // Body text.
    pax_col_t         muted_col;    // Block quotes, horizontal rules, table borders.
    pax_col_t         link_col;     // Unselected link text.
    pax_col_t         code_bg_col;  // Background behind inline/fenced code.
    pax_col_t         table_header_bg_col;
} md_style_t;

typedef struct {
    char*     href;    // Owned.
    pax_recti bounds;  // Content-relative (i.e. scroll_y = 0 at the top of the document).
} md_link_t;

typedef struct md_document md_document_t;

// Loads, parses and lays out a Markdown file for rendering at the given
// content width. Returns NULL if the file itself can't be opened or memory
// runs out; missing or undecodable images are logged and rendered as a
// placeholder instead of failing the whole load.
md_document_t* md_document_load(char const* path, int content_width, md_style_t const* style);

// Frees a document and everything it owns (decoded images included).
void md_document_free(md_document_t* doc);

// Total laid-out content height in pixels.
int md_document_height(md_document_t const* doc);

// The path the document was loaded from.
char const* md_document_path(md_document_t const* doc);

// Resolves a link/image reference against the directory of a Markdown file,
// the same way the loader resolves its images: absolute references are used
// as-is, relative ones are taken from the Markdown file's own directory.
void md_resolve_path(char const* base_md_path, char const* ref, size_t ref_len, char* out, size_t out_size);

// Draws the vertical slice [scroll_y, scroll_y + view_height) of the
// document at (dst_x, dst_y) in buf. Pass highlighted_link < 0 for none;
// otherwise that link (index into md_document_link()) is drawn with a
// highlight box behind it in highlight_col.
void md_document_draw(md_document_t const* doc, pax_buf_t* buf, int dst_x, int dst_y, int scroll_y, int view_height,
                      pax_col_t highlight_col, ptrdiff_t highlighted_link);

size_t           md_document_link_count(md_document_t const* doc);
md_link_t const* md_document_link(md_document_t const* doc, size_t index);

// Index of whichever link is closest to the natural "focus point" of the
// given viewport (content-relative scroll_y/view_height) - the top of the
// viewport until it's scrolled down by half a page, and its vertical middle
// after that - or -1 if none intersect it.
ptrdiff_t md_document_link_in_view(md_document_t const* doc, int scroll_y, int view_height);

// Index of the link before/after `from` in document order (direction < 0 /
// >= 0), clamped at both ends. Pass from < 0 to get the first (or last)
// link. Returns -1 if the document has no links.
ptrdiff_t md_document_link_step(md_document_t const* doc, ptrdiff_t from, int direction);
