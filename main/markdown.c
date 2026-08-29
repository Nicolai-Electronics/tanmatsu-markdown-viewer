// Markdown loader/layout/renderer - see markdown.h for the public API.
//
// This is a pragmatic subset of Markdown, not a full CommonMark
// implementation. Known gaps:
//  - Reference-style links/images ("[text][id]" plus a "[id]: url"
//    definition) are not resolved; they render as literal text.
//  - HTML blocks and inline HTML are rendered as literal text.
//  - Block quotes contain paragraph text only: headings, lists and code
//    blocks inside a quote are rendered as quoted paragraph text.
//  - A list item is its source line plus any immediately following
//    non-blank lines (lazy continuation). An item cannot contain a blank
//    line, so multi-paragraph list items are split into separate blocks.
//  - Footnotes, definition lists and task-list checkboxes have no special
//    rendering.
// Everything else in everyday Markdown files (like this project's own
// data/test.md) is covered: ATX and setext headings, paragraphs with
// nested inline emphasis, inline and fenced/indented code, links,
// autolinks, standalone and inline images, nested block quotes, nested
// ordered/unordered lists, horizontal rules and tables.
//
// Allocation failures are not fatal mid-parse: the strbuf/run/document
// helpers flag them and keep going without writing out of bounds, and
// md_document_load() reports the failure by returning NULL at the end.

#include "markdown.h"
#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "pax_codecs.h"
#include "pax_matrix.h"
#include "pax_text.h"

static char const TAG[] = "markdown";

// Horizontal shear used to fake an italic font.
#define ITALIC_SLANT 0.2f

// Size to draw code at. A bitmap font only stays crisp at whole multiples
// of the size it was drawn for, so round down to one rather than rendering
// a scaled, smeared version of it at the surrounding text's size.
static float code_size(pax_font_t const* font, float size) {
    if (!font || font->default_size == 0) {
        return size - 1;
    }
    float native   = (float)font->default_size;
    int   multiple = (int)(size / native);
    if (multiple < 1) {
        multiple = 1;
    }
    return native * (float)multiple;
}

// ====================== small utilities ======================

static char* md_strndup(char const* s, size_t n) {
    char* out = malloc(n + 1);
    if (!out) {
        return NULL;
    }
    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

typedef struct {
    char*  data;
    size_t len;
    size_t cap;
    bool   oom;
} strbuf_t;

static void sb_append(strbuf_t* sb, char const* text, size_t len) {
    if (sb->oom) {
        return;
    }
    if (sb->len + len + 1 > sb->cap) {
        size_t new_cap = sb->cap ? sb->cap * 2 : 64;
        while (new_cap < sb->len + len + 1) {
            new_cap *= 2;
        }
        char* grown = realloc(sb->data, new_cap);
        if (!grown) {
            sb->oom = true;
            return;
        }
        sb->data = grown;
        sb->cap  = new_cap;
    }
    memcpy(sb->data + sb->len, text, len);
    sb->len           += len;
    sb->data[sb->len]  = '\0';
}

static void sb_reset(strbuf_t* sb) {
    sb->len = 0;
    if (sb->data) {
        sb->data[0] = '\0';
    }
}

static void sb_free(strbuf_t* sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = sb->cap = 0;
}

static bool is_blank_line(char const* s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (s[i] != ' ' && s[i] != '\t') {
            return false;
        }
    }
    return true;
}

static size_t skip_spaces(char const* s, size_t len) {
    size_t i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) {
        i++;
    }
    return i;
}

// Width of the leading whitespace in columns, with tabs counted as 4.
static int indent_columns(char const* s, size_t len) {
    int cols = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == ' ') {
            cols++;
        } else if (s[i] == '\t') {
            cols += 4 - (cols % 4);
        } else {
            break;
        }
    }
    return cols;
}

static size_t rtrim_len(char const* s, size_t len) {
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r')) {
        len--;
    }
    return len;
}

static bool is_word_char(char c) {
    return isalnum((unsigned char)c) != 0;
}

void md_resolve_path(char const* base_md_path, char const* ref, size_t ref_len, char* out, size_t out_size) {
    if (out_size == 0) {
        return;
    }
    if (ref_len > 0 && ref[0] == '/') {
        snprintf(out, out_size, "%.*s", (int)ref_len, ref);
        return;
    }
    char const* slash = base_md_path ? strrchr(base_md_path, '/') : NULL;
    if (!slash) {
        snprintf(out, out_size, "%.*s", (int)ref_len, ref);
        return;
    }
    snprintf(out, out_size, "%.*s/%.*s", (int)(slash - base_md_path), base_md_path, (int)ref_len, ref);
}

// ====================== inline parsing ======================

typedef struct {
    char const* text;  // Points into the caller's block buffer.
    size_t      len;
    bool        bold;
    bool        italic;
    bool        strike;
    bool        code;
    char*       href;        // Owned; NULL if this run isn't (part of) a link.
    int         link_group;  // Runs sharing a group form one link; -1 if none.
    char*       image_src;   // Owned; non-NULL makes this an inline image (text is its alt).
} inline_run_t;

typedef struct {
    inline_run_t* runs;
    size_t        count;
    size_t        cap;
    int           next_link_group;
    bool          oom;
} inline_runs_t;

static bool ir_push(inline_runs_t* ir, inline_run_t run) {
    if (run.len == 0 && !run.image_src) {
        free(run.href);
        return true;
    }
    if (ir->oom) {
        free(run.href);
        free(run.image_src);
        return false;
    }
    if (ir->count == ir->cap) {
        size_t        new_cap = ir->cap ? ir->cap * 2 : 8;
        inline_run_t* grown   = realloc(ir->runs, new_cap * sizeof(inline_run_t));
        if (!grown) {
            ir->oom = true;
            free(run.href);
            free(run.image_src);
            return false;
        }
        ir->runs = grown;
        ir->cap  = new_cap;
    }
    ir->runs[ir->count++] = run;
    return true;
}

static void ir_free(inline_runs_t* ir) {
    for (size_t i = 0; i < ir->count; i++) {
        free(ir->runs[i].href);
        free(ir->runs[i].image_src);
    }
    free(ir->runs);
    ir->runs  = NULL;
    ir->count = ir->cap = 0;
}

// Style carried into a nested inline span.
typedef struct {
    bool bold;
    bool italic;
    bool strike;
} inline_style_t;

static void parse_inline_span(char const* s, size_t len, inline_runs_t* out, inline_style_t st);

// Index of the delimiter run that closes an emphasis span opened with
// `marklen` copies of `c`, or SIZE_MAX if the span is never closed. Code
// spans and backslash escapes are skipped so their contents can't close it.
static size_t find_emph_close(char const* s, size_t len, size_t start, char c, size_t marklen) {
    size_t j = start;
    while (j < len) {
        if (s[j] == '\\') {
            j += 2;
            continue;
        }
        if (s[j] == '`') {
            size_t k = j + 1;
            while (k < len && s[k] != '`') {
                k++;
            }
            j = (k < len) ? k + 1 : len;
            continue;
        }
        if (s[j] == c) {
            size_t run = 0;
            while (j + run < len && s[j + run] == c) {
                run++;
            }
            // A longer run than we opened with is a nested stronger
            // emphasis (e.g. "**" inside a "*" span), not our closer.
            if (run == marklen || (marklen > 1 && run > marklen)) {
                return j;
            }
            j += run;
            continue;
        }
        j++;
    }
    return SIZE_MAX;
}

// End of a bracketed span starting at `open` (which must be '['), i.e. the
// index of the matching ']', or SIZE_MAX. Nested brackets are balanced.
static size_t find_bracket_close(char const* s, size_t len, size_t open) {
    int    depth = 1;
    size_t j     = open + 1;
    while (j < len) {
        if (s[j] == '\\') {
            j += 2;
            continue;
        }
        if (s[j] == '[') {
            depth++;
        } else if (s[j] == ']') {
            depth--;
            if (depth == 0) {
                return j;
            }
        }
        j++;
    }
    return SIZE_MAX;
}

// Parses "(dest "optional title")" starting at `open` (which must be '(').
// Fills the destination span and returns the index just past the ')', or
// SIZE_MAX if there's no closing parenthesis.
static size_t parse_link_target(char const* s, size_t len, size_t open, size_t* dest_start, size_t* dest_len) {
    size_t k = open + 1;
    while (k < len && (s[k] == ' ' || s[k] == '\t')) {
        k++;
    }
    size_t start = k;
    if (k < len && s[k] == '<') {
        k++;
        start = k;
        while (k < len && s[k] != '>' && s[k] != ')') {
            k++;
        }
        *dest_start = start;
        *dest_len   = k - start;
        if (k < len && s[k] == '>') {
            k++;
        }
    } else {
        while (k < len && s[k] != ')' && s[k] != ' ' && s[k] != '\t') {
            k++;
        }
        *dest_start = start;
        *dest_len   = k - start;
    }
    while (k < len && s[k] != ')') {
        k++;
    }
    if (k >= len) {
        return SIZE_MAX;
    }
    return k + 1;
}

// Parses inline Markdown (emphasis/strikethrough/code/links/autolinks/
// images) out of a single already-joined block of text (a paragraph,
// heading, list item, block quote or table cell). Runs point into `s` - the
// caller must keep `s` alive at least until the resulting text has been
// copied out by the layout stage. `st` is the emphasis inherited from an
// enclosing span, so nesting composes.
static void parse_inline_span(char const* s, size_t len, inline_runs_t* out, inline_style_t st) {
    size_t i           = 0;
    size_t plain_start = 0;

#define FLUSH_PLAIN()                                                                                                 \
    do {                                                                                                              \
        if (i > plain_start) {                                                                                        \
            ir_push(out, (inline_run_t){s + plain_start, i - plain_start, st.bold, st.italic, st.strike, false, NULL, \
                                        -1, NULL});                                                                   \
        }                                                                                                             \
    } while (0)

    while (i < len) {
        char c = s[i];

        if (c == '\\' && i + 1 < len) {
            FLUSH_PLAIN();
            ir_push(out, (inline_run_t){s + i + 1, 1, st.bold, st.italic, st.strike, false, NULL, -1, NULL});
            i           += 2;
            plain_start  = i;
            continue;
        }

        if (c == '`') {
            size_t j = i + 1;
            while (j < len && s[j] != '`') {
                j++;
            }
            if (j < len) {
                FLUSH_PLAIN();
                // Code spans are verbatim, but keep any inherited emphasis.
                ir_push(out,
                        (inline_run_t){s + i + 1, j - (i + 1), st.bold, st.italic, st.strike, true, NULL, -1, NULL});
                i           = j + 1;
                plain_start = i;
                continue;
            }
        }

        // Inline image: ![alt](src "title")
        if (c == '!' && i + 1 < len && s[i + 1] == '[') {
            size_t close = find_bracket_close(s, len, i + 1);
            if (close != SIZE_MAX && close + 1 < len && s[close + 1] == '(') {
                size_t src_start, src_len;
                size_t after = parse_link_target(s, len, close + 1, &src_start, &src_len);
                if (after != SIZE_MAX && src_len > 0) {
                    FLUSH_PLAIN();
                    char* src = md_strndup(s + src_start, src_len);
                    if (src) {
                        ir_push(out, (inline_run_t){s + i + 2, close - (i + 2), st.bold, st.italic, st.strike, false,
                                                    NULL, -1, src});
                    } else {
                        out->oom = true;
                    }
                    i           = after;
                    plain_start = i;
                    continue;
                }
            }
        }

        // Inline link: [label](href "title")
        if (c == '[') {
            size_t close = find_bracket_close(s, len, i);
            if (close != SIZE_MAX && close + 1 < len && s[close + 1] == '(') {
                size_t href_start, href_len;
                size_t after = parse_link_target(s, len, close + 1, &href_start, &href_len);
                if (after != SIZE_MAX) {
                    FLUSH_PLAIN();
                    // The label is parsed as inline content of its own, so
                    // "[**bold** link](url)" keeps its emphasis; every run
                    // it produces shares one link group.
                    int    group     = out->next_link_group++;
                    size_t first_run = out->count;
                    parse_inline_span(s + i + 1, close - (i + 1), out, st);
                    for (size_t r = first_run; r < out->count; r++) {
                        char* href = md_strndup(s + href_start, href_len);
                        // A nested link inside the label is replaced by the
                        // outer one; drop the href it claimed first.
                        free(out->runs[r].href);
                        out->runs[r].href       = href;
                        out->runs[r].link_group = group;
                        if (!href) {
                            out->oom = true;
                        }
                    }
                    i           = after;
                    plain_start = i;
                    continue;
                }
            }
        }

        // Autolink: <https://example.com>
        if (c == '<') {
            size_t j = i + 1;
            while (j < len && s[j] != '>' && s[j] != ' ') {
                j++;
            }
            if (j < len && s[j] == '>' && j > i + 1) {
                bool looks_url = false;
                for (size_t k = i + 1; k < j; k++) {
                    if (s[k] == ':') {
                        looks_url = true;
                        break;
                    }
                }
                if (looks_url) {
                    FLUSH_PLAIN();
                    char* href = md_strndup(s + i + 1, j - (i + 1));
                    if (!href) {
                        out->oom = true;
                    }
                    ir_push(out, (inline_run_t){s + i + 1, j - (i + 1), st.bold, st.italic, st.strike, false, href,
                                                out->next_link_group++, NULL});
                    i           = j + 1;
                    plain_start = i;
                    continue;
                }
            }
        }

        // Emphasis: *, **, ***, _, __, ___ (nests, and composes with the
        // emphasis of any enclosing span).
        if (c == '*' || c == '_') {
            size_t run = 0;
            while (i + run < len && s[i + run] == c) {
                run++;
            }
            size_t marklen        = run > 3 ? 3 : run;
            bool   intraword_okay = c == '*' || i == 0 || !is_word_char(s[i - 1]);
            if (marklen > 0 && intraword_okay) {
                size_t j = find_emph_close(s, len, i + marklen, c, marklen);
                if (j != SIZE_MAX && j > i + marklen) {
                    bool closes_cleanly = c == '*' || j + marklen >= len || !is_word_char(s[j + marklen]);
                    if (closes_cleanly) {
                        FLUSH_PLAIN();
                        inline_style_t inner = st;
                        if (marklen == 1 || marklen == 3) {
                            inner.italic = true;
                        }
                        if (marklen >= 2) {
                            inner.bold = true;
                        }
                        parse_inline_span(s + i + marklen, j - (i + marklen), out, inner);
                        i           = j + marklen;
                        plain_start = i;
                        continue;
                    }
                }
            }
        }

        // Strikethrough: ~~text~~ (also nests).
        if (c == '~' && i + 1 < len && s[i + 1] == '~') {
            size_t j = find_emph_close(s, len, i + 2, '~', 2);
            if (j != SIZE_MAX && j > i + 2) {
                FLUSH_PLAIN();
                inline_style_t inner = st;
                inner.strike         = true;
                parse_inline_span(s + i + 2, j - (i + 2), out, inner);
                i           = j + 2;
                plain_start = i;
                continue;
            }
        }

        i++;
    }
    FLUSH_PLAIN();
#undef FLUSH_PLAIN
}

static void parse_inline(char const* s, size_t len, inline_runs_t* out) {
    memset(out, 0, sizeof(*out));
    parse_inline_span(s, len, out, (inline_style_t){false, false, false});
}

// ====================== document model ======================

typedef enum {
    OP_TEXT,
    OP_RECT,
    OP_IMAGE,
} op_type_t;

typedef struct {
    op_type_t type;
    int       x, y, w, h;
    pax_col_t color;

    // OP_TEXT
    pax_font_t const* font;
    float             font_size;
    char*             text;  // Owned.
    bool              bold;
    bool              italic;
    bool              strike;

    // OP_IMAGE
    pax_buf_t* image;
} draw_op_t;

// Decoded images are cached by resolved path so the measure pass and the
// draw pass share one decode, and a file referenced twice is decoded once.
// A failed decode is cached too (buf == NULL) to avoid retrying it.
typedef struct {
    char*      path;  // Owned.
    pax_buf_t* buf;   // Owned; NULL if the image couldn't be loaded.
} md_image_t;

struct md_document {
    draw_op_t* ops;
    size_t     op_count;
    size_t     op_cap;

    md_link_t* links;
    size_t     link_count;
    size_t     link_cap;

    md_image_t* images;
    size_t      image_count;
    size_t      image_cap;

    int content_width;
    int content_height;

    md_style_t style;
    char       path[512];  // Path this document was loaded from.
    bool       oom;
};

static draw_op_t* doc_push_op(md_document_t* doc) {
    if (doc->oom) {
        return NULL;
    }
    if (doc->op_count == doc->op_cap) {
        size_t     new_cap = doc->op_cap ? doc->op_cap * 2 : 64;
        draw_op_t* grown   = realloc(doc->ops, new_cap * sizeof(draw_op_t));
        if (!grown) {
            doc->oom = true;
            return NULL;
        }
        doc->ops    = grown;
        doc->op_cap = new_cap;
    }
    draw_op_t* op = &doc->ops[doc->op_count++];
    memset(op, 0, sizeof(*op));
    return op;
}

static void doc_push_rect(md_document_t* doc, int x, int y, int w, int h, pax_col_t color) {
    draw_op_t* op = doc_push_op(doc);
    if (!op) {
        return;
    }
    op->type  = OP_RECT;
    op->x     = x;
    op->y     = y;
    op->w     = w;
    op->h     = h;
    op->color = color;
}

static ptrdiff_t doc_add_link(md_document_t* doc, char const* href) {
    if (doc->oom) {
        return -1;
    }
    if (doc->link_count == doc->link_cap) {
        size_t     new_cap = doc->link_cap ? doc->link_cap * 2 : 8;
        md_link_t* grown   = realloc(doc->links, new_cap * sizeof(md_link_t));
        if (!grown) {
            doc->oom = true;
            return -1;
        }
        doc->links    = grown;
        doc->link_cap = new_cap;
    }
    char* copy = md_strndup(href, strlen(href));
    if (!copy) {
        doc->oom = true;
        return -1;
    }
    doc->links[doc->link_count] = (md_link_t){copy, (pax_recti){0, 0, 0, 0}};
    return (ptrdiff_t)doc->link_count++;
}

static void doc_union_link(md_document_t* doc, ptrdiff_t link_idx, int x, int y, int w, int h) {
    if (link_idx < 0 || (size_t)link_idx >= doc->link_count) {
        return;
    }
    pax_recti* r = &doc->links[link_idx].bounds;
    if (r->w == 0 && r->h == 0) {
        *r = (pax_recti){x, y, w, h};
        return;
    }
    int x0 = r->x < x ? r->x : x;
    int y0 = r->y < y ? r->y : y;
    int x1 = (r->x + r->w) > (x + w) ? (r->x + r->w) : (x + w);
    int y1 = (r->y + r->h) > (y + h) ? (r->y + r->h) : (y + h);
    *r     = (pax_recti){x0, y0, x1 - x0, y1 - y0};
}

// Loads (or returns the cached decode of) an image referenced by the
// document. Returns NULL if it can't be read or decoded.
static pax_buf_t* doc_get_image(md_document_t* doc, char const* src, size_t src_len) {
    if (src_len == 0) {
        return NULL;
    }
    // Skip anything that looks like a remote URL - loading only ever goes
    // through fopen() for local files, per this feature's requirements.
    for (size_t i = 0; i + 2 < src_len; i++) {
        if (src[i] == ':' && src[i + 1] == '/' && src[i + 2] == '/') {
            ESP_LOGW(TAG, "Skipping remote image reference: %.*s", (int)src_len, src);
            return NULL;
        }
    }

    char path[512];
    md_resolve_path(doc->path, src, src_len, path, sizeof(path));

    for (size_t i = 0; i < doc->image_count; i++) {
        if (strcmp(doc->images[i].path, path) == 0) {
            return doc->images[i].buf;
        }
    }

    pax_buf_t* img = NULL;
    FILE*      fd  = fopen(path, "rb");
    if (!fd) {
        ESP_LOGW(TAG, "Failed to open image %s", path);
    } else {
        img = calloc(1, sizeof(pax_buf_t));
        if (img && !pax_decode_png_fd(img, fd, PAX_BUF_32_8888ARGB, 0)) {
            ESP_LOGW(TAG, "Failed to decode image %s", path);
            free(img);
            img = NULL;
        }
        fclose(fd);
    }

    if (doc->image_count == doc->image_cap) {
        size_t      new_cap = doc->image_cap ? doc->image_cap * 2 : 8;
        md_image_t* grown   = realloc(doc->images, new_cap * sizeof(md_image_t));
        if (!grown) {
            doc->oom = true;
            if (img) {
                pax_buf_destroy(img);
                free(img);
            }
            return NULL;
        }
        doc->images    = grown;
        doc->image_cap = new_cap;
    }
    char* path_copy = md_strndup(path, strlen(path));
    if (!path_copy) {
        doc->oom = true;
        if (img) {
            pax_buf_destroy(img);
            free(img);
        }
        return NULL;
    }
    doc->images[doc->image_count++] = (md_image_t){path_copy, img};
    return img;
}

// ====================== layout engine ======================

// Word-wraps `runs` into [x0, x1) starting at y0. With emit == false the
// pass only measures the resulting height (used to size backgrounds and
// table rows ahead of the real pass); images are still resolved either way,
// so both passes agree on the geometry. force_bold applies to every run
// regardless of its own emphasis (used for headings and table headers).
static int layout_runs(md_document_t* doc, bool emit, inline_run_t const* runs, size_t run_count, int x0, int x1,
                       int y0, float size, bool force_bold) {
    md_style_t const* style            = &doc->style;
    float             space_w          = pax_text_size(style->font, size, " ").x;
    int               line_h           = (int)(size * 1.4f);
    int               x                = x0;
    int               y                = y0;
    int               cur_line_h       = line_h;  // Grows for lines holding a tall inline image.
    bool              line_has_content = false;
    // Whether the source had whitespace before whatever comes next. Runs
    // abut when the Markdown has no space between them, so "**bold**," does
    // not render as "bold ,".
    bool              want_space       = false;

    int       open_group = -1;  // Link group the current link index belongs to.
    ptrdiff_t link_idx   = -1;

// Moves the cursor to where the next `width` pixels of content go, wrapping
// to the next line if they don't fit.
#define PLACE(width)                                     \
    do {                                                 \
        if (line_has_content) {                          \
            int advance = want_space ? (int)space_w : 0; \
            if (x + advance + (int)(width) > x1) {       \
                x                 = x0;                  \
                y                += cur_line_h;          \
                cur_line_h        = line_h;              \
                line_has_content  = false;               \
            } else {                                     \
                x += advance;                            \
            }                                            \
        }                                                \
        want_space = false;                              \
    } while (0)

    for (size_t ri = 0; ri < run_count; ri++) {
        inline_run_t const* r      = &runs[ri];
        pax_font_t const*   rfont  = r->code ? style->font_mono : style->font;
        float               rsize  = r->code ? code_size(style->font_mono, size) : size;
        pax_col_t           rcolor = r->href ? style->link_col : style->fg_col;
        bool                rbold  = force_bold || r->bold;

        if (r->href) {
            // All runs of one link share a single link entry, so a link
            // with emphasis inside it stays one target.
            if (emit && (r->link_group < 0 || r->link_group != open_group)) {
                link_idx   = doc_add_link(doc, r->href);
                open_group = r->link_group;
            }
        } else {
            open_group = -1;
            link_idx   = -1;
        }

        if (r->image_src) {
            pax_buf_t* img = doc_get_image(doc, r->image_src, strlen(r->image_src));
            if (img) {
                int iw     = pax_buf_get_width(img);
                int ih     = pax_buf_get_height(img);
                int max_w  = x1 - x0;
                int disp_w = iw, disp_h = ih;
                if (iw > max_w && iw > 0) {
                    disp_w = max_w;
                    disp_h = (int)((long)ih * max_w / iw);
                }
                PLACE(disp_w);
                if (emit) {
                    draw_op_t* op = doc_push_op(doc);
                    if (op) {
                        op->type  = OP_IMAGE;
                        op->x     = x;
                        op->y     = y;
                        op->w     = disp_w;
                        op->h     = disp_h;
                        op->image = img;
                    }
                    doc_union_link(doc, link_idx, x, y, disp_w, disp_h);
                }
                if (disp_h > cur_line_h) {
                    cur_line_h = disp_h;
                }
                x                += disp_w;
                line_has_content  = true;
                continue;
            }
            // Fall through and render the alt text as a placeholder below.
        }

        char        placeholder[160];
        char const* text = r->text;
        size_t      tlen = r->len;
        if (r->image_src) {
            int n = snprintf(placeholder, sizeof(placeholder), "[image: %.*s]", (int)r->len, r->text);
            text  = placeholder;
            tlen  = (n < 0) ? 0 : ((size_t)n < sizeof(placeholder) ? (size_t)n : sizeof(placeholder) - 1);
        }

        size_t wi = 0;
        while (wi < tlen) {
            size_t space_start = wi;
            while (wi < tlen && (text[wi] == ' ' || text[wi] == '\t')) {
                wi++;
            }
            if (wi > space_start) {
                want_space = true;
            }
            size_t wstart = wi;
            while (wi < tlen && text[wi] != ' ' && text[wi] != '\t') {
                wi++;
            }
            size_t wlen = wi - wstart;
            if (wlen == 0) {
                continue;
            }

            char* word = md_strndup(text + wstart, wlen);
            if (!word) {
                doc->oom = true;
                break;
            }
            pax_vec2f wordsz = pax_text_size(rfont, rsize, word);
            float     wordw  = wordsz.x + (rbold ? 1 : 0);

            PLACE(wordw);

            if (emit) {
                if (r->code) {
                    doc_push_rect(doc, x - 2, y - 1, (int)wordw + 4, line_h - 2, style->code_bg_col);
                }
                draw_op_t* op = doc_push_op(doc);
                if (op) {
                    op->type      = OP_TEXT;
                    op->x         = x;
                    op->y         = y;
                    op->w         = (int)wordw;
                    op->h         = line_h;
                    op->color     = rcolor;
                    op->font      = rfont;
                    op->font_size = rsize;
                    op->text      = word;
                    op->bold      = rbold;
                    op->italic    = r->italic;
                    op->strike    = r->strike;
                    word          = NULL;
                }
                doc_union_link(doc, link_idx, x, y, (int)wordw, line_h);
            }
            free(word);

            x                += (int)wordw;
            line_has_content  = true;
        }

        // A run ending in whitespace separates it from the next one.
        if (tlen > 0 && (text[tlen - 1] == ' ' || text[tlen - 1] == '\t')) {
            want_space = true;
        }
    }
#undef PLACE

    if (line_has_content) {
        y += cur_line_h;
    }
    return y - y0;
}

// ====================== block parsing + layout ======================

typedef struct {
    size_t start, len;  // Slice of the source buffer, not including the line terminator.
} line_span_t;

static bool is_hr_line(char const* s, size_t len) {
    if (len < 3) {
        return false;
    }
    char c     = 0;
    int  count = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == ' ' || s[i] == '\t') {
            continue;
        }
        if (s[i] != '-' && s[i] != '*' && s[i] != '_') {
            return false;
        }
        if (c == 0) {
            c = s[i];
        } else if (s[i] != c) {
            return false;
        }
        count++;
    }
    return count >= 3;
}

// Heading level of a setext underline ("===" -> 1, "---" -> 2), or 0 if the
// line isn't one.
static int setext_level(char const* s, size_t len) {
    if (len == 0) {
        return 0;
    }
    char c = s[0];
    if (c != '=' && c != '-') {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        if (s[i] != c) {
            return 0;
        }
    }
    return c == '=' ? 1 : 2;
}

typedef enum {
    ALIGN_LEFT,
    ALIGN_CENTER,
    ALIGN_RIGHT
} cell_align_t;

// Returns true and fills *cols if `s` looks like a table separator row
// ("---|:---:|---:" etc, at least one '-' and only -,:,|,space allowed).
static bool parse_table_separator(char const* s, size_t len, cell_align_t* aligns, int* out_col_count, int max_cols) {
    int    col_count = 0;
    size_t i         = 0;
    bool   any_dash  = false;
    while (i < len) {
        while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '|')) {
            i++;
        }
        if (i >= len) {
            break;
        }
        size_t cell_start = i;
        while (i < len && s[i] != '|') {
            if (s[i] != '-' && s[i] != ':' && s[i] != ' ' && s[i] != '\t') {
                return false;
            }
            if (s[i] == '-') {
                any_dash = true;
            }
            i++;
        }
        size_t cell_end = i;
        while (cell_end > cell_start && (s[cell_end - 1] == ' ' || s[cell_end - 1] == '\t')) {
            cell_end--;
        }
        if (cell_end == cell_start) {
            continue;
        }
        bool         left  = s[cell_start] == ':';
        bool         right = s[cell_end - 1] == ':';
        cell_align_t align = ALIGN_LEFT;
        if (left && right) {
            align = ALIGN_CENTER;
        } else if (right) {
            align = ALIGN_RIGHT;
        } else if (left) {
            align = ALIGN_LEFT;
        }
        if (col_count < max_cols) {
            aligns[col_count] = align;
        }
        col_count++;
    }
    *out_col_count = col_count;
    return any_dash && col_count > 0;
}

// Splits a table row line into cell text spans (trimmed), respecting a
// leading/trailing '|'. Returns the number of cells found (capped at
// max_cols).
static int split_table_row(char const* s, size_t len, line_span_t* cells, int max_cols) {
    int    count = 0;
    size_t i     = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '|')) {
        i++;
    }
    while (i < len && count < max_cols) {
        size_t cell_start = i;
        while (i < len && s[i] != '|') {
            i++;
        }
        size_t cell_end = i;
        while (cell_end > cell_start && (s[cell_end - 1] == ' ' || s[cell_end - 1] == '\t')) {
            cell_end--;
        }
        while (cell_start < cell_end && (s[cell_start] == ' ' || s[cell_start] == '\t')) {
            cell_start++;
        }
        cells[count].start = cell_start;
        cells[count].len   = cell_end - cell_start;
        count++;
        if (i < len && s[i] == '|') {
            i++;
        }
        while (i < len && (s[i] == ' ' || s[i] == '\t')) {
            i++;
        }
    }
    return count;
}

// Tries to parse `s` as a standalone "![alt](src)" image line (optionally
// followed only by whitespace). Returns true on match. Such an image gets a
// block of its own, centred and scaled to the content width, rather than
// being wrapped into a line of text.
static bool parse_standalone_image(char const* s, size_t len, char const** alt, size_t* alt_len, char const** src,
                                   size_t* src_len) {
    size_t i = skip_spaces(s, len);
    if (i + 1 >= len || s[i] != '!' || s[i + 1] != '[') {
        return false;
    }
    size_t j = find_bracket_close(s, len, i + 1);
    if (j == SIZE_MAX || j + 1 >= len || s[j + 1] != '(') {
        return false;
    }
    *alt     = s + i + 2;
    *alt_len = j - (i + 2);
    size_t src_start, dest_len;
    size_t after = parse_link_target(s, len, j + 1, &src_start, &dest_len);
    if (after == SIZE_MAX) {
        return false;
    }
    *src     = s + src_start;
    *src_len = dest_len;
    while (after < len && (s[after] == ' ' || s[after] == '\t')) {
        after++;
    }
    return after == len;
}

typedef struct {
    bool   ok;
    size_t marker_len;  // Bytes of "- " / "12. " to strip from the line.
    bool   ordered;
    char   text[16];  // Rendered marker ("1." or a bullet glyph).
} list_marker_t;

// Bullet glyphs by nesting depth: filled disc, hollow circle, small square.
static char const* const LIST_BULLETS[3] = {"\xE2\x80\xA2", "\xE2\x97\xA6", "\xE2\x96\xAA"};

static list_marker_t parse_list_marker(char const* t, size_t tlen, int depth) {
    list_marker_t lm = {0};
    if (tlen >= 2 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') {
        lm.ok         = true;
        lm.marker_len = 2;
        snprintf(lm.text, sizeof(lm.text), "%s", LIST_BULLETS[depth % 3]);
        return lm;
    }
    size_t d = 0;
    while (d < tlen && t[d] >= '0' && t[d] <= '9') {
        d++;
    }
    if (d > 0 && d < tlen && (t[d] == '.' || t[d] == ')') && d + 1 < tlen && t[d + 1] == ' ') {
        lm.ok         = true;
        lm.ordered    = true;
        lm.marker_len = d + 2;
        snprintf(lm.text, sizeof(lm.text), "%.*s%c", (int)(d > 6 ? 6 : d), t, t[d]);
    }
    return lm;
}

#define MAX_TABLE_COLS 8

// One pass over the joined text of a block: parse its inline runs, lay them
// out, then free the transient run array. Returns the height consumed.
static int layout_block_text(md_document_t* doc, char const* text, size_t len, int x0, int x1, int y0, float size,
                             bool force_bold) {
    inline_runs_t runs;
    parse_inline(text, len, &runs);
    if (runs.oom) {
        doc->oom = true;
    }
    int h = layout_runs(doc, true, runs.runs, runs.count, x0, x1, y0, size, force_bold);
    ir_free(&runs);
    return h;
}

// Lays out a code block (fenced or indented): a background rect sized by a
// measure pass, then one verbatim monospace line per source line. Returns
// the height of the laid-out text (the background extends 4px beyond it on
// either side).
static int layout_code_block(md_document_t* doc, char const* code, size_t code_len, int x0, int x1, int y0) {
    int text_x0 = x0 + 8;
    int text_x1 = x1 - 8;
    int h       = 0;
    for (int pass = 0; pass < 2; pass++) {
        bool   emit = pass == 1;
        size_t i    = 0;
        int    yy   = y0;
        if (emit) {
            if (h == 0) {
                h = (int)(doc->style.base_size * 1.4f);
            }
            doc_push_rect(doc, x0, y0 - 4, x1 - x0, h + 8, doc->style.code_bg_col);
        }
        while (i <= code_len) {
            size_t start = i;
            while (i < code_len && code[i] != '\n') {
                i++;
            }
            inline_run_t run  = {code + start, i - start, false, false, false, true, NULL, -1, NULL};
            yy               += layout_runs(doc, emit, &run, 1, text_x0, text_x1, yy, doc->style.base_size, false);
            if (i >= code_len) {
                break;
            }
            i++;
        }
        if (!emit) {
            h = yy - y0;
        }
    }
    return h;
}

static float const HEADING_SIZES[6] = {30, 26, 22, 19, 17, 16};

// Lays out a heading of the given level (1-6) and advances *y past it.
static void layout_heading(md_document_t* doc, char const* text, size_t len, int margin_x, int content_right, int* y,
                           int level) {
    *y    += (level == 1) ? 14 : 10;
    int h  = layout_block_text(doc, text, len, margin_x, content_right, *y, HEADING_SIZES[level - 1], true);
    *y    += h;
    if (level <= 2) {
        doc_push_rect(doc, margin_x, *y + 2, content_right - margin_x, 2, doc->style.muted_col);
        *y += 4;
    }
    *y += 10;
}

// Horizontal offset of one level of block quote nesting.
#define QUOTE_INDENT  12
// Horizontal offset of one level of list nesting.
#define LIST_INDENT   20
// Gap between a list marker and its text.
#define LIST_TEXT_GAP 22

static void flush_paragraph(md_document_t* doc, strbuf_t* para, int* quote_depth, int margin_x, int content_right,
                            int* y) {
    if (para->len == 0) {
        *quote_depth = 0;
        return;
    }
    int depth = *quote_depth;
    if (depth > 0) {
        int text_x0 = margin_x + depth * QUOTE_INDENT + 6;
        int y0      = *y;
        int h = layout_block_text(doc, para->data, para->len, text_x0, content_right, *y, doc->style.base_size, false);
        for (int d = 0; d < depth; d++) {
            doc_push_rect(doc, margin_x + d * QUOTE_INDENT, y0, 3, h, doc->style.muted_col);
        }
        *y += h + 10;
    } else {
        int h = layout_block_text(doc, para->data, para->len, margin_x, content_right, *y, doc->style.base_size, false);
        *y += h + 10;
    }
    sb_reset(para);
    *quote_depth = 0;
}

md_document_t* md_document_load(char const* path, int content_width, md_style_t const* style) {
    FILE* fd = fopen(path, "rb");
    if (!fd) {
        ESP_LOGE(TAG, "Failed to open markdown file %s", path);
        return NULL;
    }
    fseek(fd, 0, SEEK_END);
    long fsize = ftell(fd);
    fseek(fd, 0, SEEK_SET);
    if (fsize < 0) {
        fclose(fd);
        return NULL;
    }
    char* src = malloc((size_t)fsize + 1);
    if (!src) {
        ESP_LOGE(TAG, "Out of memory reading %s", path);
        fclose(fd);
        return NULL;
    }
    size_t nread = fread(src, 1, (size_t)fsize, fd);
    fclose(fd);
    src[nread] = '\0';

    md_document_t* doc = calloc(1, sizeof(md_document_t));
    if (!doc) {
        free(src);
        return NULL;
    }
    doc->style         = *style;
    doc->content_width = content_width;
    snprintf(doc->path, sizeof(doc->path), "%s", path);

    // Split into lines up front so table parsing can look one line ahead.
    line_span_t* lines      = NULL;
    size_t       line_cap   = 0;
    size_t       line_count = 0;
    {
        size_t i = 0;
        while (i <= nread) {
            size_t start = i;
            while (i < nread && src[i] != '\n') {
                i++;
            }
            size_t len = rtrim_len(src + start, i - start);
            if (line_count == line_cap) {
                size_t       new_cap = line_cap ? line_cap * 2 : 64;
                line_span_t* grown   = realloc(lines, new_cap * sizeof(line_span_t));
                if (!grown) {
                    doc->oom = true;
                    break;
                }
                lines    = grown;
                line_cap = new_cap;
            }
            lines[line_count++] = (line_span_t){start, len};
            if (i >= nread) {
                break;
            }
            i++;
        }
    }

    int const margin_x      = 4;
    int const content_right = content_width - margin_x;
    int       y             = 0;

    strbuf_t para           = {0};
    int      quote_depth    = 0;
    // Index of the last line consumed by a list item, so indentation that
    // follows a list can be told apart from an indented code block.
    size_t   last_list_line = SIZE_MAX;

    for (size_t li = 0; li < line_count && !doc->oom; li++) {
        char const* line     = src + lines[li].start;
        size_t      line_len = lines[li].len;
        size_t      lead     = skip_spaces(line, line_len);
        char const* trimmed  = line + lead;
        size_t      tlen     = line_len - lead;
        int         indent   = indent_columns(line, line_len);

        // Fenced code block.
        if (tlen >= 3 && (strncmp(trimmed, "```", 3) == 0 || strncmp(trimmed, "~~~", 3) == 0)) {
            flush_paragraph(doc, &para, &quote_depth, margin_x, content_right, &y);
            char     fence[4] = {trimmed[0], trimmed[0], trimmed[0], 0};
            strbuf_t code     = {0};
            li++;
            while (li < line_count) {
                char const* cl      = src + lines[li].start;
                size_t      cll     = lines[li].len;
                size_t      cl_lead = skip_spaces(cl, cll);
                if (cll - cl_lead >= 3 && strncmp(cl + cl_lead, fence, 3) == 0) {
                    break;
                }
                sb_append(&code, cl, cll);
                sb_append(&code, "\n", 1);
                li++;
            }
            if (code.oom) {
                doc->oom = true;
            }
            y += layout_code_block(doc, code.data ? code.data : "", code.len, margin_x, content_right, y) + 10;
            sb_free(&code);
            continue;
        }

        // Indented code block: four columns of indent, outside a paragraph
        // and outside a list (where indentation means nesting, not code).
        bool in_list_context = false;
        if (last_list_line != SIZE_MAX) {
            in_list_context = true;
            for (size_t k = last_list_line + 1; k < li; k++) {
                if (!is_blank_line(src + lines[k].start, lines[k].len)) {
                    in_list_context = false;
                    break;
                }
            }
        }
        if (indent >= 4 && para.len == 0 && tlen > 0 && !in_list_context) {
            strbuf_t code = {0};
            size_t   last = li;
            while (li < line_count) {
                char const* cl  = src + lines[li].start;
                size_t      cll = lines[li].len;
                if (is_blank_line(cl, cll)) {
                    // Blank lines belong to the block only if more indented
                    // code follows; trailing ones end it.
                    size_t look = li + 1;
                    while (look < line_count && is_blank_line(src + lines[look].start, lines[look].len)) {
                        look++;
                    }
                    if (look >= line_count || indent_columns(src + lines[look].start, lines[look].len) < 4) {
                        break;
                    }
                    sb_append(&code, "\n", 1);
                    li   = look - 1;
                    last = li;
                    li++;
                    continue;
                }
                if (indent_columns(cl, cll) < 4) {
                    break;
                }
                // Strip exactly four columns of indent.
                size_t strip = 0;
                int    cols  = 0;
                while (strip < cll && cols < 4) {
                    cols += (cl[strip] == '\t') ? 4 - (cols % 4) : 1;
                    strip++;
                }
                sb_append(&code, cl + strip, cll - strip);
                sb_append(&code, "\n", 1);
                last = li;
                li++;
            }
            if (code.oom) {
                doc->oom = true;
            }
            y += layout_code_block(doc, code.data ? code.data : "", code.len, margin_x, content_right, y) + 10;
            sb_free(&code);
            li = last;  // The loop's li++ moves past the last code line.
            continue;
        }

        if (tlen == 0) {
            flush_paragraph(doc, &para, &quote_depth, margin_x, content_right, &y);
            continue;
        }

        // Setext heading: an "===" or "---" underline turns the paragraph
        // collected so far into a heading. Checked before the horizontal
        // rule so "---" under text underlines it instead of drawing a rule.
        {
            int level = setext_level(trimmed, tlen);
            if (level && para.len > 0 && quote_depth == 0) {
                layout_heading(doc, para.data, para.len, margin_x, content_right, &y, level);
                sb_reset(&para);
                continue;
            }
        }

        // ATX heading.
        if (trimmed[0] == '#') {
            size_t hashes = 0;
            while (hashes < tlen && trimmed[hashes] == '#') {
                hashes++;
            }
            if (hashes >= 1 && hashes <= 6 && hashes < tlen && trimmed[hashes] == ' ') {
                flush_paragraph(doc, &para, &quote_depth, margin_x, content_right, &y);
                size_t htext_start = hashes + 1;
                size_t htext_len   = tlen - htext_start;
                while (htext_len > 0 && trimmed[htext_start + htext_len - 1] == '#') {
                    htext_len--;
                }
                while (htext_len > 0 && trimmed[htext_start + htext_len - 1] == ' ') {
                    htext_len--;
                }
                layout_heading(doc, trimmed + htext_start, htext_len, margin_x, content_right, &y, (int)hashes);
                continue;
            }
        }

        // Horizontal rule.
        if (is_hr_line(trimmed, tlen)) {
            flush_paragraph(doc, &para, &quote_depth, margin_x, content_right, &y);
            y += 8;
            doc_push_rect(doc, margin_x, y, content_right - margin_x, 2, doc->style.muted_col);
            y += 10;
            continue;
        }

        // Standalone image.
        {
            char const* alt;
            size_t      alt_len;
            char const* src_ref;
            size_t      src_len;
            if (parse_standalone_image(trimmed, tlen, &alt, &alt_len, &src_ref, &src_len)) {
                flush_paragraph(doc, &para, &quote_depth, margin_x, content_right, &y);
                pax_buf_t* img = doc_get_image(doc, src_ref, src_len);
                if (img) {
                    int iw     = pax_buf_get_width(img);
                    int ih     = pax_buf_get_height(img);
                    int max_w  = content_right - margin_x;
                    int disp_w = iw, disp_h = ih;
                    if (iw > max_w && iw > 0) {
                        disp_w = max_w;
                        disp_h = (int)((long)ih * max_w / iw);
                    }
                    draw_op_t* op = doc_push_op(doc);
                    if (op) {
                        op->type  = OP_IMAGE;
                        op->x     = margin_x + (max_w - disp_w) / 2;
                        op->y     = y;
                        op->w     = disp_w;
                        op->h     = disp_h;
                        op->image = img;
                    }
                    y += disp_h + 10;
                } else {
                    char placeholder[160];
                    snprintf(placeholder, sizeof(placeholder), "[image: %.*s]", (int)alt_len, alt);
                    int h  = layout_block_text(doc, placeholder, strlen(placeholder), margin_x, content_right, y,
                                               doc->style.base_size, false);
                    y     += h + 10;
                }
                continue;
            }
        }

        // Block quote, possibly nested ("> > quoted quote").
        if (trimmed[0] == '>') {
            size_t qstart = 0;
            int    depth  = 0;
            while (qstart < tlen && trimmed[qstart] == '>') {
                depth++;
                qstart++;
                if (qstart < tlen && trimmed[qstart] == ' ') {
                    qstart++;
                }
            }
            if (depth != quote_depth) {
                // A change of nesting starts a new quote paragraph.
                flush_paragraph(doc, &para, &quote_depth, margin_x, content_right, &y);
                quote_depth = depth;
            }
            if (para.len > 0) {
                sb_append(&para, " ", 1);
            }
            sb_append(&para, trimmed + qstart, tlen - qstart);
            continue;
        }

        // List item (unordered or ordered), nested by indentation.
        {
            int           depth = indent / 2;
            list_marker_t lm    = parse_list_marker(trimmed, tlen, depth > 4 ? 4 : depth);
            if (lm.ok) {
                if (depth > 4) {
                    depth = 4;
                }
                flush_paragraph(doc, &para, &quote_depth, margin_x, content_right, &y);

                // Lazy continuation: following non-blank lines that don't
                // start a block of their own belong to this item.
                strbuf_t item = {0};
                sb_append(&item, trimmed + lm.marker_len, tlen - lm.marker_len);
                while (li + 1 < line_count) {
                    char const* nl      = src + lines[li + 1].start;
                    size_t      nll     = lines[li + 1].len;
                    size_t      nl_lead = skip_spaces(nl, nll);
                    char const* nt      = nl + nl_lead;
                    size_t      ntl     = nll - nl_lead;
                    if (ntl == 0 || nt[0] == '>' || nt[0] == '#' || is_hr_line(nt, ntl) || setext_level(nt, ntl) ||
                        (ntl >= 3 && (strncmp(nt, "```", 3) == 0 || strncmp(nt, "~~~", 3) == 0)) ||
                        parse_list_marker(nt, ntl, 0).ok) {
                        break;
                    }
                    sb_append(&item, " ", 1);
                    sb_append(&item, nt, ntl);
                    li++;
                }
                if (item.oom) {
                    doc->oom = true;
                }

                int marker_x = margin_x + depth * LIST_INDENT;
                int text_x   = marker_x + LIST_TEXT_GAP;
                int marker_h =
                    layout_block_text(doc, lm.text, strlen(lm.text), marker_x, text_x, y, doc->style.base_size, false);
                int text_h = layout_block_text(doc, item.data ? item.data : "", item.len, text_x, content_right, y,
                                               doc->style.base_size, false);
                sb_free(&item);
                y              += (marker_h > text_h ? marker_h : text_h) + 6;
                last_list_line  = li;
                continue;
            }
        }

        // Table (current line is a header candidate if it has a '|' in it
        // and the *next* line is a valid separator row). Without the '|'
        // requirement a "---" setext underline would read as a
        // single-column separator row.
        if (li + 1 < line_count && memchr(trimmed, '|', tlen) != NULL) {
            char const*  next      = src + lines[li + 1].start;
            size_t       next_len  = lines[li + 1].len;
            size_t       next_lead = skip_spaces(next, next_len);
            cell_align_t aligns[MAX_TABLE_COLS];
            int          col_count = 0;
            if (parse_table_separator(next + next_lead, next_len - next_lead, aligns, &col_count, MAX_TABLE_COLS) &&
                col_count > 0) {
                flush_paragraph(doc, &para, &quote_depth, margin_x, content_right, &y);
                if (col_count > MAX_TABLE_COLS) {
                    col_count = MAX_TABLE_COLS;
                }

                // Gather all rows (header + body) as line indices.
                size_t header_line = li;
                size_t body_start  = li + 2;
                size_t body_end    = body_start;
                while (body_end < line_count) {
                    char const* bl      = src + lines[body_end].start;
                    size_t      bll     = lines[body_end].len;
                    size_t      bl_lead = skip_spaces(bl, bll);
                    if (bll - bl_lead == 0 || memchr(bl + bl_lead, '|', bll - bl_lead) == NULL) {
                        break;
                    }
                    body_end++;
                }
                size_t row_count = 1 + (body_end - body_start);

                // Natural column widths from single-line measurement.
                int       col_w[MAX_TABLE_COLS] = {0};
                int const cell_pad              = 6;
                for (size_t r = 0; r < row_count; r++) {
                    size_t      rl_idx = (r == 0) ? header_line : body_start + (r - 1);
                    char const* rl     = src + lines[rl_idx].start;
                    size_t      rll    = lines[rl_idx].len;
                    line_span_t cells[MAX_TABLE_COLS];
                    int         n = split_table_row(rl, rll, cells, col_count);
                    for (int c = 0; c < n; c++) {
                        char* cell_text = md_strndup(rl + cells[c].start, cells[c].len);
                        if (!cell_text) {
                            doc->oom = true;
                            break;
                        }
                        int w = (int)pax_text_size(doc->style.font, doc->style.base_size, cell_text).x;
                        free(cell_text);
                        w += cell_pad * 2;
                        if (w > col_w[c]) {
                            col_w[c] = w;
                        }
                    }
                }
                int total_w = 0;
                for (int c = 0; c < col_count; c++) {
                    if (col_w[c] < 30) {
                        col_w[c] = 30;
                    }
                    total_w += col_w[c];
                }
                int avail = content_right - margin_x;
                if (total_w > avail && total_w > 0) {
                    for (int c = 0; c < col_count; c++) {
                        col_w[c] = col_w[c] * avail / total_w;
                        if (col_w[c] < 20) {
                            col_w[c] = 20;
                        }
                    }
                }

                int table_x0 = margin_x;
                int row_y    = y;
                for (size_t r = 0; r < row_count; r++) {
                    size_t      rl_idx = (r == 0) ? header_line : body_start + (r - 1);
                    char const* rl     = src + lines[rl_idx].start;
                    size_t      rll    = lines[rl_idx].len;
                    line_span_t cells[MAX_TABLE_COLS];
                    int         n = split_table_row(rl, rll, cells, col_count);

                    // Measure this row's height first (cells can wrap), then
                    // lay it out for real at the correct row_y below.
                    int row_h = (int)(doc->style.base_size * 1.4f);
                    {
                        int cx = table_x0;
                        for (int c = 0; c < col_count; c++) {
                            if (c < n) {
                                inline_runs_t runs;
                                parse_inline(rl + cells[c].start, cells[c].len, &runs);
                                if (runs.oom) {
                                    doc->oom = true;
                                }
                                int h = layout_runs(doc, false, runs.runs, runs.count, cx + cell_pad,
                                                    cx + col_w[c] - cell_pad, 0, doc->style.base_size, r == 0);
                                ir_free(&runs);
                                if (h > row_h) {
                                    row_h = h;
                                }
                            }
                            cx += col_w[c];
                        }
                    }
                    row_h += cell_pad;

                    if (r == 0) {
                        doc_push_rect(doc, table_x0, row_y, avail, row_h, doc->style.table_header_bg_col);
                    }

                    int cx = table_x0;
                    for (int c = 0; c < col_count; c++) {
                        if (c < n) {
                            layout_block_text(doc, rl + cells[c].start, cells[c].len, cx + cell_pad,
                                              cx + col_w[c] - cell_pad, row_y + cell_pad / 2, doc->style.base_size,
                                              r == 0);
                        }
                        cx += col_w[c];
                    }
                    // Column separators + row bottom border.
                    cx = table_x0;
                    for (int c = 0; c <= col_count; c++) {
                        doc_push_rect(doc, cx, row_y, 1, row_h, doc->style.muted_col);
                        if (c < col_count) {
                            cx += col_w[c];
                        }
                    }
                    doc_push_rect(doc, table_x0, row_y + row_h, avail, 1, doc->style.muted_col);

                    row_y += row_h;
                }
                y  = row_y + 10;
                li = body_end - 1;  // Loop's `li++` moves past the last body row.
                continue;
            }
        }

        // Plain paragraph text (default).
        if (para.len > 0) {
            sb_append(&para, " ", 1);
        }
        sb_append(&para, trimmed, tlen);
        if (para.oom) {
            doc->oom = true;
        }
    }

    flush_paragraph(doc, &para, &quote_depth, margin_x, content_right, &y);
    sb_free(&para);
    free(lines);
    free(src);

    if (doc->oom) {
        ESP_LOGE(TAG, "Out of memory laying out %s", path);
        md_document_free(doc);
        return NULL;
    }

    doc->content_height = y;
    return doc;
}

void md_document_free(md_document_t* doc) {
    if (!doc) {
        return;
    }
    for (size_t i = 0; i < doc->op_count; i++) {
        free(doc->ops[i].text);
    }
    free(doc->ops);
    for (size_t i = 0; i < doc->link_count; i++) {
        free(doc->links[i].href);
    }
    free(doc->links);
    for (size_t i = 0; i < doc->image_count; i++) {
        free(doc->images[i].path);
        if (doc->images[i].buf) {
            pax_buf_destroy(doc->images[i].buf);
            free(doc->images[i].buf);
        }
    }
    free(doc->images);
    free(doc);
}

int md_document_height(md_document_t const* doc) {
    return doc->content_height;
}

char const* md_document_path(md_document_t const* doc) {
    return doc->path;
}

size_t md_document_link_count(md_document_t const* doc) {
    return doc->link_count;
}

md_link_t const* md_document_link(md_document_t const* doc, size_t index) {
    if (index >= doc->link_count) {
        return NULL;
    }
    return &doc->links[index];
}

ptrdiff_t md_document_link_in_view(md_document_t const* doc, int scroll_y, int view_height) {
    // Near the top of the document there's nothing above to anchor to, so
    // prefer the topmost link in view (matches scroll_y == 0 selecting the
    // very first link). Past half a viewport of scrolling, anchor to the
    // vertical middle of the viewport instead - re-selecting whichever link
    // is nearest the center as you scroll feels more natural than always
    // jumping to the top-most one once you're mid-document.
    int anchor_y = (scroll_y >= view_height / 2) ? (scroll_y + view_height / 2) : scroll_y;

    ptrdiff_t best      = -1;
    int       best_dist = 0;
    for (size_t i = 0; i < doc->link_count; i++) {
        pax_recti const* b   = &doc->links[i].bounds;
        int              top = b->y, bottom = b->y + b->h;
        if (bottom > scroll_y && top < scroll_y + view_height) {
            int center = b->y + b->h / 2;
            int dist   = center > anchor_y ? center - anchor_y : anchor_y - center;
            if (best < 0 || dist < best_dist) {
                best      = (ptrdiff_t)i;
                best_dist = dist;
            }
        }
    }
    return best;
}

ptrdiff_t md_document_link_step(md_document_t const* doc, ptrdiff_t from, int direction) {
    if (doc->link_count == 0) {
        return -1;
    }
    if (from < 0) {
        return direction >= 0 ? 0 : (ptrdiff_t)doc->link_count - 1;
    }
    ptrdiff_t next = from + (direction >= 0 ? 1 : -1);
    if (next < 0 || (size_t)next >= doc->link_count) {
        return from;
    }
    return next;
}

void md_document_draw(md_document_t const* doc, pax_buf_t* buf, int dst_x, int dst_y, int scroll_y, int view_height,
                      pax_col_t highlight_col, ptrdiff_t highlighted_link) {
    if (highlighted_link >= 0 && (size_t)highlighted_link < doc->link_count) {
        pax_recti const* b = &doc->links[highlighted_link].bounds;
        pax_draw_rect(buf, highlight_col, dst_x + b->x - 3, dst_y + (b->y - scroll_y) - 2, b->w + 6, b->h + 4);
    }

    for (size_t i = 0; i < doc->op_count; i++) {
        draw_op_t const* op = &doc->ops[i];
        int              y0 = op->y - scroll_y;
        int              y1 = y0 + (op->h > 0 ? op->h : 1);
        if (y1 < 0 || y0 > view_height) {
            continue;
        }
        int sx = dst_x + op->x;
        int sy = dst_y + y0;
        switch (op->type) {
            case OP_RECT:
                pax_simple_rect(buf, op->color, sx, sy, op->w, op->h);
                break;
            case OP_IMAGE:
                pax_draw_image_sized(buf, op->image, sx, sy, op->w, op->h);
                break;
            case OP_TEXT:
                // There is no italic font, so italics are drawn by shearing
                // the glyphs about the bottom of their line box.
                if (op->italic) {
                    pax_push_2d(buf);
                    pax_apply_2d(buf, matrix_2d_translate(0, (float)(sy + op->h)));
                    pax_apply_2d(buf, matrix_2d_shear(0, -ITALIC_SLANT));
                    pax_apply_2d(buf, matrix_2d_translate(0, (float)-(sy + op->h)));
                }
                pax_draw_text(buf, op->color, op->font, op->font_size, sx, sy, op->text);
                if (op->bold) {
                    pax_draw_text(buf, op->color, op->font, op->font_size, sx + 1, sy, op->text);
                }
                if (op->italic) {
                    pax_pop_2d(buf);
                }
                if (op->strike) {
                    pax_simple_rect(buf, op->color, sx, sy + op->h / 2, op->w, 1);
                }
                break;
        }
    }
}
