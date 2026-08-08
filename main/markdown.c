// Markdown loader/layout/renderer - see markdown.h for the public API.
//
// This is a pragmatic subset of Markdown, not a full CommonMark
// implementation. Known gaps:
//  - No nested inline emphasis (e.g. "**bold *and italic* **" won't nest;
//    the first "**...**" match wins and its contents are taken verbatim).
//  - No nested block quotes or lists, and list items don't support
//    multi-line lazy continuation - each list item is exactly one source
//    line.
//  - Only fenced code blocks (```), not indented ones.
//  - Images are only recognized when they're the sole content of their
//    line; an image mixed into running text is left as literal text.
//  - Only setext headings (===/---  underlines) are not supported; use
//    #/##/etc.
// These cover everyday Markdown files (like this project's own
// data/test.md) without the complexity of a full parser.

#include "markdown.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "pax_codecs.h"
#include "pax_text.h"

static char const TAG[] = "markdown";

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
} strbuf_t;

static void sb_append(strbuf_t* sb, char const* text, size_t len) {
    if (sb->len + len + 1 > sb->cap) {
        size_t new_cap = sb->cap ? sb->cap * 2 : 64;
        while (new_cap < sb->len + len + 1) {
            new_cap *= 2;
        }
        sb->data = realloc(sb->data, new_cap);
        sb->cap  = new_cap;
    }
    memcpy(sb->data + sb->len, text, len);
    sb->len         += len;
    sb->data[sb->len] = '\0';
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

static size_t rtrim_len(char const* s, size_t len) {
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r')) {
        len--;
    }
    return len;
}

// ====================== inline parsing ======================

typedef struct {
    char const* text;
    size_t      len;
    bool        bold;
    bool        italic;
    bool        strike;
    bool        code;
    char*       href;  // Owned; NULL if this run isn't a link.
} inline_run_t;

typedef struct {
    inline_run_t* runs;
    size_t        count;
    size_t        cap;
} inline_runs_t;

static void ir_push(inline_runs_t* ir, char const* text, size_t len, bool bold, bool italic, bool strike, bool code,
                    char* href) {
    if (len == 0 && !href) {
        return;
    }
    if (ir->count == ir->cap) {
        ir->cap  = ir->cap ? ir->cap * 2 : 8;
        ir->runs = realloc(ir->runs, ir->cap * sizeof(inline_run_t));
    }
    ir->runs[ir->count++] = (inline_run_t){text, len, bold, italic, strike, code, href};
}

static void ir_free(inline_runs_t* ir) {
    for (size_t i = 0; i < ir->count; i++) {
        free(ir->runs[i].href);
    }
    free(ir->runs);
    ir->runs  = NULL;
    ir->count = ir->cap = 0;
}

// Parses inline Markdown (emphasis/strikethrough/code/links/autolinks) out
// of a single already-joined block of text (a paragraph, heading, list
// item, block quote or table cell). Runs point into `s` - the caller must
// keep `s` alive at least until the resulting text has been copied out by
// the layout stage.
static void parse_inline(char const* s, size_t len, inline_runs_t* out) {
    memset(out, 0, sizeof(*out));
    size_t i           = 0;
    size_t plain_start = 0;

    while (i < len) {
        char c = s[i];

        if (c == '\\' && i + 1 < len) {
            if (i > plain_start) {
                ir_push(out, s + plain_start, i - plain_start, false, false, false, false, NULL);
            }
            ir_push(out, s + i + 1, 1, false, false, false, false, NULL);
            i += 2;
            plain_start = i;
            continue;
        }

        if (c == '`') {
            size_t j = i + 1;
            while (j < len && s[j] != '`') {
                j++;
            }
            if (j < len) {
                if (i > plain_start) {
                    ir_push(out, s + plain_start, i - plain_start, false, false, false, false, NULL);
                }
                ir_push(out, s + i + 1, j - (i + 1), false, false, false, true, NULL);
                i           = j + 1;
                plain_start = i;
                continue;
            }
        }

        if (c == '[') {
            size_t j     = i + 1;
            int    depth = 1;
            while (j < len && depth > 0) {
                if (s[j] == '[') {
                    depth++;
                } else if (s[j] == ']') {
                    depth--;
                    if (depth == 0) {
                        break;
                    }
                }
                j++;
            }
            if (j < len && s[j] == ']' && j + 1 < len && s[j + 1] == '(') {
                size_t k = j + 2;
                while (k < len && s[k] != ')') {
                    k++;
                }
                if (k < len) {
                    size_t href_start = j + 2;
                    size_t href_end   = href_start;
                    while (href_end < k && s[href_end] != ' ' && s[href_end] != '\t') {
                        href_end++;
                    }
                    if (i > plain_start) {
                        ir_push(out, s + plain_start, i - plain_start, false, false, false, false, NULL);
                    }
                    char* href = md_strndup(s + href_start, href_end - href_start);
                    ir_push(out, s + i + 1, j - (i + 1), false, false, false, false, href);
                    i           = k + 1;
                    plain_start = i;
                    continue;
                }
            }
        }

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
                    if (i > plain_start) {
                        ir_push(out, s + plain_start, i - plain_start, false, false, false, false, NULL);
                    }
                    char* href = md_strndup(s + i + 1, j - (i + 1));
                    ir_push(out, s + i + 1, j - (i + 1), false, false, false, false, href);
                    i           = j + 1;
                    plain_start = i;
                    continue;
                }
            }
        }

        if (c == '*' || c == '_') {
            bool   dbl     = i + 1 < len && s[i + 1] == c;
            size_t marklen = dbl ? 2 : 1;
            size_t j       = i + marklen;
            while (j + marklen <= len) {
                if (s[j] == c && (!dbl || (j + 1 < len && s[j + 1] == c))) {
                    break;
                }
                j++;
            }
            if (j + marklen <= len && j > i + marklen - 1 && s[j] == c) {
                if (i > plain_start) {
                    ir_push(out, s + plain_start, i - plain_start, false, false, false, false, NULL);
                }
                ir_push(out, s + i + marklen, j - (i + marklen), dbl, !dbl, false, false, NULL);
                i           = j + marklen;
                plain_start = i;
                continue;
            }
        }

        if (c == '~' && i + 1 < len && s[i + 1] == '~') {
            size_t j = i + 2;
            while (j + 1 < len && !(s[j] == '~' && s[j + 1] == '~')) {
                j++;
            }
            if (j + 1 < len && s[j] == '~' && s[j + 1] == '~') {
                if (i > plain_start) {
                    ir_push(out, s + plain_start, i - plain_start, false, false, false, false, NULL);
                }
                ir_push(out, s + i + 2, j - (i + 2), false, false, true, false, NULL);
                i           = j + 2;
                plain_start = i;
                continue;
            }
        }

        i++;
    }
    if (i > plain_start) {
        ir_push(out, s + plain_start, i - plain_start, false, false, false, false, NULL);
    }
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
    bool              strike;

    // OP_IMAGE
    pax_buf_t* image;
} draw_op_t;

struct md_document {
    draw_op_t* ops;
    size_t     op_count;
    size_t     op_cap;

    md_link_t* links;
    size_t     link_count;
    size_t     link_cap;

    pax_buf_t** images;
    size_t      image_count;
    size_t      image_cap;

    int content_width;
    int content_height;

    md_style_t style;
};

static draw_op_t* doc_push_op(md_document_t* doc) {
    if (doc->op_count == doc->op_cap) {
        doc->op_cap = doc->op_cap ? doc->op_cap * 2 : 64;
        doc->ops    = realloc(doc->ops, doc->op_cap * sizeof(draw_op_t));
    }
    draw_op_t* op = &doc->ops[doc->op_count++];
    memset(op, 0, sizeof(*op));
    return op;
}

static void doc_push_rect(md_document_t* doc, int x, int y, int w, int h, pax_col_t color) {
    draw_op_t* op = doc_push_op(doc);
    op->type      = OP_RECT;
    op->x = x; op->y = y; op->w = w; op->h = h;
    op->color     = color;
}

static ptrdiff_t doc_add_link(md_document_t* doc, char const* href) {
    if (doc->link_count == doc->link_cap) {
        doc->link_cap = doc->link_cap ? doc->link_cap * 2 : 8;
        doc->links    = realloc(doc->links, doc->link_cap * sizeof(md_link_t));
    }
    doc->links[doc->link_count] = (md_link_t){md_strndup(href, strlen(href)), (pax_recti){0, 0, 0, 0}};
    return (ptrdiff_t)doc->link_count++;
}

static void doc_union_link(md_document_t* doc, ptrdiff_t link_idx, int x, int y, int w, int h) {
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

// ====================== layout engine ======================

// Word-wraps `runs` into [x0, x1) starting at y0, optionally emitting draw
// ops into `doc` (pass doc = NULL to only measure the resulting height,
// used to size backgrounds ahead of the real pass). force_bold applies to
// every run regardless of its own emphasis (used for headings).
static int layout_runs(
    md_document_t* doc, inline_run_t const* runs, size_t run_count, int x0, int x1, int y0,
    pax_font_t const* font, pax_font_t const* font_mono, float size, pax_col_t fg_col, pax_col_t link_col,
    pax_col_t code_bg_col, bool force_bold
) {
    float space_w        = pax_text_size(font, size, " ").x;
    int   line_h          = (int)(size * 1.4f);
    int   x                = x0;
    int   y                = y0;
    bool  line_has_content = false;

    for (size_t ri = 0; ri < run_count; ri++) {
        inline_run_t const* r     = &runs[ri];
        pax_font_t const*   rfont = r->code ? font_mono : font;
        float                rsize = r->code ? size - 1 : size;
        pax_col_t            rcolor = r->href ? link_col : fg_col;
        bool                 rbold  = force_bold || r->bold;

        ptrdiff_t link_idx = -1;
        if (doc && r->href) {
            link_idx = doc_add_link(doc, r->href);
        }

        size_t wi = 0;
        while (wi < r->len) {
            while (wi < r->len && r->text[wi] == ' ') {
                wi++;
            }
            size_t wstart = wi;
            while (wi < r->len && r->text[wi] != ' ') {
                wi++;
            }
            size_t wlen = wi - wstart;
            if (wlen == 0) {
                continue;
            }

            char*     word   = md_strndup(r->text + wstart, wlen);
            pax_vec2f wordsz = pax_text_size(rfont, rsize, word);
            float     wordw  = wordsz.x + (rbold ? 1 : 0);

            if (line_has_content && x + (int)space_w + (int)wordw > x1) {
                x = x0;
                y += line_h;
                line_has_content = false;
            } else if (line_has_content) {
                x += (int)space_w;
            }

            if (x + (int)wordw > x1 && x != x0) {
                x = x0;
                y += line_h;
            }

            if (doc) {
                if (r->code) {
                    doc_push_rect(doc, x - 2, y - 1, (int)wordw + 4, line_h - 2, code_bg_col);
                }
                draw_op_t* op = doc_push_op(doc);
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
                op->strike    = r->strike;
                if (link_idx >= 0) {
                    doc_union_link(doc, link_idx, x, y, (int)wordw, line_h);
                }
            } else {
                free(word);
            }

            x += (int)wordw;
            line_has_content = true;
        }
    }

    if (line_has_content) {
        y += line_h;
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
    char  c     = 0;
    int   count = 0;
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

typedef enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } cell_align_t;

// Returns true and fills *cols if `s` looks like a table separator row
// ("---|:---:|---:" etc, at least one '-' and only -,:,|,space allowed).
static bool parse_table_separator(char const* s, size_t len, cell_align_t* aligns, int* out_col_count, int max_cols) {
    int   col_count = 0;
    size_t i         = 0;
    bool  any_dash   = false;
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
        bool left  = s[cell_start] == ':';
        bool right = s[cell_end - 1] == ':';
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
// followed only by whitespace). Returns true on match.
static bool parse_standalone_image(
    char const* s, size_t len, char const** alt, size_t* alt_len, char const** src, size_t* src_len
) {
    size_t i = skip_spaces(s, len);
    if (i + 1 >= len || s[i] != '!' || s[i + 1] != '[') {
        return false;
    }
    size_t j = i + 2;
    while (j < len && s[j] != ']') {
        j++;
    }
    if (j >= len || j + 1 >= len || s[j + 1] != '(') {
        return false;
    }
    *alt     = s + i + 2;
    *alt_len = j - (i + 2);
    size_t k = j + 2;
    while (k < len && s[k] != ')' && s[k] != ' ' && s[k] != '\t') {
        k++;
    }
    *src     = s + j + 2;
    *src_len = k - (j + 2);
    while (k < len && s[k] != ')') {
        k++;
    }
    if (k >= len) {
        return false;
    }
    k++;
    while (k < len && (s[k] == ' ' || s[k] == '\t')) {
        k++;
    }
    return k == len;
}

#define MAX_TABLE_COLS 8

static pax_buf_t* load_image(char const* md_dir, char const* src, size_t src_len) {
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

    char path[1024];
    if (src[0] == '/') {
        snprintf(path, sizeof(path), "%.*s", (int)src_len, src);
    } else if (md_dir[0] == '\0') {
        snprintf(path, sizeof(path), "%.*s", (int)src_len, src);
    } else {
        snprintf(path, sizeof(path), "%s/%.*s", md_dir, (int)src_len, src);
    }

    FILE* fd = fopen(path, "rb");
    if (!fd) {
        ESP_LOGW(TAG, "Failed to open image %s", path);
        return NULL;
    }
    pax_buf_t* img = calloc(1, sizeof(pax_buf_t));
    if (!img) {
        fclose(fd);
        return NULL;
    }
    if (!pax_decode_png_fd(img, fd, PAX_BUF_32_8888ARGB, 0)) {
        ESP_LOGW(TAG, "Failed to decode image %s", path);
        fclose(fd);
        free(img);
        return NULL;
    }
    fclose(fd);
    return img;
}

// One pass over the joined text of a block: parse its inline runs, lay them
// out, then free the transient run array. Returns the height consumed.
static int layout_block_text(
    md_document_t* doc, char const* text, size_t len, int x0, int x1, int y0, float size, bool force_bold
) {
    inline_runs_t runs;
    parse_inline(text, len, &runs);
    int h = layout_runs(
        doc, runs.runs, runs.count, x0, x1, y0, doc->style.font, doc->style.font_mono, size, doc->style.fg_col,
        doc->style.link_col, doc->style.code_bg_col, force_bold
    );
    ir_free(&runs);
    return h;
}

static float const HEADING_SIZES[6] = {30, 26, 22, 19, 17, 16};

static void flush_paragraph(md_document_t* doc, strbuf_t* para, bool* in_quote, int margin_x, int content_right,
                            int* y) {
    if (para->len == 0) {
        return;
    }
    if (*in_quote) {
        int bar_x = margin_x;
        int y0    = *y;
        int h     = layout_block_text(doc, para->data, para->len, margin_x + 14, content_right, *y, doc->style.base_size,
                                      false);
        doc_push_rect(doc, bar_x, y0, 3, h, doc->style.muted_col);
        *y += h + 10;
    } else {
        int h  = layout_block_text(doc, para->data, para->len, margin_x, content_right, *y, doc->style.base_size,
                                   false);
        *y    += h + 10;
    }
    sb_reset(para);
    *in_quote = false;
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
        fclose(fd);
        return NULL;
    }
    size_t nread = fread(src, 1, (size_t)fsize, fd);
    fclose(fd);
    src[nread] = '\0';

    char md_dir[900];
    {
        char const* slash = strrchr(path, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - path);
            if (dlen >= sizeof(md_dir)) {
                dlen = sizeof(md_dir) - 1;
            }
            memcpy(md_dir, path, dlen);
            md_dir[dlen] = '\0';
        } else {
            md_dir[0] = '\0';
        }
    }

    md_document_t* doc = calloc(1, sizeof(md_document_t));
    doc->style          = *style;
    doc->content_width   = content_width;

    // Split into lines up front so table parsing can look one line ahead.
    line_span_t* lines     = NULL;
    size_t       line_cap  = 0;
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
                line_cap = line_cap ? line_cap * 2 : 64;
                lines    = realloc(lines, line_cap * sizeof(line_span_t));
            }
            lines[line_count++] = (line_span_t){start, len};
            if (i >= nread) {
                break;
            }
            i++;
        }
    }

    int const margin_x       = 4;
    int const content_right  = content_width - margin_x;
    int       y               = 0;

    strbuf_t para = {0};
    bool     in_quote = false;

    for (size_t li = 0; li < line_count; li++) {
        char const* line     = src + lines[li].start;
        size_t      line_len = lines[li].len;
        size_t      lead     = skip_spaces(line, line_len);
        char const* trimmed  = line + lead;
        size_t      tlen     = line_len - lead;

        // Fenced code block.
        if (tlen >= 3 && (strncmp(trimmed, "```", 3) == 0 || strncmp(trimmed, "~~~", 3) == 0)) {
            flush_paragraph(doc, &para, &in_quote, margin_x, content_right, &y);
            char fence[4] = {trimmed[0], trimmed[0], trimmed[0], 0};
            strbuf_t code = {0};
            li++;
            while (li < line_count) {
                char const* cl  = src + lines[li].start;
                size_t      cll = lines[li].len;
                size_t      cl_lead = skip_spaces(cl, cll);
                if (cll - cl_lead >= 3 && strncmp(cl + cl_lead, fence, 3) == 0) {
                    break;
                }
                sb_append(&code, cl, cll);
                sb_append(&code, "\n", 1);
                li++;
            }
            // Measure first (to size the background), then draw for real.
            int y0 = y;
            int h  = 0;
            {
                size_t i = 0;
                int    yy = y0;
                while (i <= code.len) {
                    size_t start = i;
                    while (i < code.len && code.data[i] != '\n') {
                        i++;
                    }
                    inline_run_t run = {code.data + start, i - start, false, false, false, true, NULL};
                    yy += layout_runs(
                        NULL, &run, 1, margin_x + 8, content_right - 8, yy, doc->style.font, doc->style.font_mono,
                        doc->style.base_size, doc->style.fg_col, doc->style.link_col, doc->style.code_bg_col, false
                    );
                    if (i >= code.len) {
                        break;
                    }
                    i++;
                }
                h = yy - y0;
            }
            if (h == 0) {
                h = (int)(doc->style.base_size * 1.4f);
            }
            doc_push_rect(doc, margin_x, y0 - 4, content_right - margin_x, h + 8, doc->style.code_bg_col);
            {
                size_t i = 0;
                int    yy = y0;
                while (i <= code.len) {
                    size_t start = i;
                    while (i < code.len && code.data[i] != '\n') {
                        i++;
                    }
                    inline_run_t run = {code.data + start, i - start, false, false, false, true, NULL};
                    yy += layout_runs(
                        doc, &run, 1, margin_x + 8, content_right - 8, yy, doc->style.font, doc->style.font_mono,
                        doc->style.base_size, doc->style.fg_col, doc->style.link_col, doc->style.code_bg_col, false
                    );
                    if (i >= code.len) {
                        break;
                    }
                    i++;
                }
            }
            sb_free(&code);
            y = y0 + h + 10;
            continue;
        }

        if (tlen == 0) {
            flush_paragraph(doc, &para, &in_quote, margin_x, content_right, &y);
            continue;
        }

        // Heading.
        if (trimmed[0] == '#') {
            size_t hashes = 0;
            while (hashes < tlen && trimmed[hashes] == '#') {
                hashes++;
            }
            if (hashes >= 1 && hashes <= 6 && hashes < tlen && trimmed[hashes] == ' ') {
                flush_paragraph(doc, &para, &in_quote, margin_x, content_right, &y);
                size_t htext_start = hashes + 1;
                size_t htext_len   = tlen - htext_start;
                while (htext_len > 0 && trimmed[htext_start + htext_len - 1] == '#') {
                    htext_len--;
                }
                while (htext_len > 0 && trimmed[htext_start + htext_len - 1] == ' ') {
                    htext_len--;
                }
                y += (hashes == 1) ? 14 : 10;
                int h = layout_block_text(
                    doc, trimmed + htext_start, htext_len, margin_x, content_right, y, HEADING_SIZES[hashes - 1],
                    true
                );
                y += h;
                if (hashes <= 2) {
                    doc_push_rect(doc, margin_x, y + 2, content_right - margin_x, 2, doc->style.muted_col);
                    y += 4;
                }
                y += 10;
                continue;
            }
        }

        // Horizontal rule.
        if (is_hr_line(trimmed, tlen)) {
            flush_paragraph(doc, &para, &in_quote, margin_x, content_right, &y);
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
                flush_paragraph(doc, &para, &in_quote, margin_x, content_right, &y);
                pax_buf_t* img = load_image(md_dir, src_ref, src_len);
                if (img) {
                    if (doc->image_count == doc->image_cap) {
                        doc->image_cap = doc->image_cap ? doc->image_cap * 2 : 8;
                        doc->images    = realloc(doc->images, doc->image_cap * sizeof(pax_buf_t*));
                    }
                    doc->images[doc->image_count++] = img;

                    int iw = pax_buf_get_width(img);
                    int ih = pax_buf_get_height(img);
                    int max_w = content_right - margin_x;
                    int disp_w = iw, disp_h = ih;
                    if (iw > max_w && iw > 0) {
                        disp_w = max_w;
                        disp_h = (int)((long)ih * max_w / iw);
                    }
                    draw_op_t* op = doc_push_op(doc);
                    op->type      = OP_IMAGE;
                    op->x         = margin_x + (max_w - disp_w) / 2;
                    op->y         = y;
                    op->w         = disp_w;
                    op->h         = disp_h;
                    op->image     = img;
                    y            += disp_h + 10;
                } else {
                    char placeholder[160];
                    snprintf(placeholder, sizeof(placeholder), "[image: %.*s]", (int)alt_len, alt);
                    int h = layout_block_text(
                        doc, placeholder, strlen(placeholder), margin_x, content_right, y, doc->style.base_size,
                        false
                    );
                    y += h + 10;
                }
                continue;
            }
        }

        // Block quote.
        if (trimmed[0] == '>') {
            if (!in_quote) {
                flush_paragraph(doc, &para, &in_quote, margin_x, content_right, &y);
                in_quote = true;
            }
            size_t qstart = 1;
            if (qstart < tlen && trimmed[qstart] == ' ') {
                qstart++;
            }
            if (para.len > 0) {
                sb_append(&para, " ", 1);
            }
            sb_append(&para, trimmed + qstart, tlen - qstart);
            continue;
        }

        // List item (unordered or ordered).
        {
            bool   is_list = false;
            size_t marker_len = 0;
            char   marker_buf[16] = {0};
            if (tlen >= 2 && (trimmed[0] == '-' || trimmed[0] == '*' || trimmed[0] == '+') && trimmed[1] == ' ') {
                is_list    = true;
                marker_len = 2;
                snprintf(marker_buf, sizeof(marker_buf), "%s", "\xE2\x80\xA2");  // bullet
            } else {
                size_t d = 0;
                while (d < tlen && trimmed[d] >= '0' && trimmed[d] <= '9') {
                    d++;
                }
                if (d > 0 && d < tlen && (trimmed[d] == '.' || trimmed[d] == ')') && d + 1 < tlen
                    && trimmed[d + 1] == ' ') {
                    is_list    = true;
                    marker_len = d + 2;
                    snprintf(marker_buf, sizeof(marker_buf), "%.*s%c", (int)d, trimmed, trimmed[d]);
                }
            }
            if (is_list) {
                flush_paragraph(doc, &para, &in_quote, margin_x, content_right, &y);
                int indent   = margin_x + 22;
                int marker_h = layout_block_text(doc, marker_buf, strlen(marker_buf), margin_x, indent, y,
                                                 doc->style.base_size, false);
                int text_h   = layout_block_text(doc, trimmed + marker_len, tlen - marker_len, indent, content_right,
                                                 y, doc->style.base_size, false);
                y += (marker_h > text_h ? marker_h : text_h) + 6;
                continue;
            }
        }

        // Table (current line is a header candidate if the *next* line is a
        // valid separator row).
        if (li + 1 < line_count) {
            char const* next     = src + lines[li + 1].start;
            size_t      next_len = lines[li + 1].len;
            size_t      next_lead = skip_spaces(next, next_len);
            cell_align_t aligns[MAX_TABLE_COLS];
            int          col_count = 0;
            if (parse_table_separator(next + next_lead, next_len - next_lead, aligns, &col_count, MAX_TABLE_COLS)
                && col_count > 0) {
                flush_paragraph(doc, &para, &in_quote, margin_x, content_right, &y);
                if (col_count > MAX_TABLE_COLS) {
                    col_count = MAX_TABLE_COLS;
                }

                // Gather all rows (header + body) as line indices.
                size_t header_line = li;
                size_t body_start  = li + 2;
                size_t body_end    = body_start;
                while (body_end < line_count) {
                    char const* bl  = src + lines[body_end].start;
                    size_t      bll = lines[body_end].len;
                    size_t      bl_lead = skip_spaces(bl, bll);
                    if (bll - bl_lead == 0 || memchr(bl + bl_lead, '|', bll - bl_lead) == NULL) {
                        break;
                    }
                    body_end++;
                }
                size_t row_count = 1 + (body_end - body_start);

                // Natural column widths from single-line measurement.
                int col_w[MAX_TABLE_COLS] = {0};
                int const cell_pad        = 6;
                for (size_t r = 0; r < row_count; r++) {
                    size_t rl_idx = (r == 0) ? header_line : body_start + (r - 1);
                    char const* rl  = src + lines[rl_idx].start;
                    size_t      rll = lines[rl_idx].len;
                    line_span_t cells[MAX_TABLE_COLS];
                    int         n = split_table_row(rl, rll, cells, col_count);
                    for (int c = 0; c < n; c++) {
                        char* cell_text = md_strndup(rl + cells[c].start, cells[c].len);
                        int   w         = (int)pax_text_size(doc->style.font, doc->style.base_size, cell_text).x;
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
                    size_t rl_idx = (r == 0) ? header_line : body_start + (r - 1);
                    char const* rl  = src + lines[rl_idx].start;
                    size_t      rll = lines[rl_idx].len;
                    line_span_t cells[MAX_TABLE_COLS];
                    int         n = split_table_row(rl, rll, cells, col_count);

                    // Measure this row's height first (cells can wrap), then
                    // lay it out for real at the correct row_y below - the
                    // NULL doc here means "measure only, don't emit ops".
                    int row_h = (int)(doc->style.base_size * 1.4f);
                    {
                        int cx = table_x0;
                        for (int c = 0; c < col_count; c++) {
                            if (c < n) {
                                inline_runs_t runs;
                                parse_inline(rl + cells[c].start, cells[c].len, &runs);
                                int h = layout_runs(
                                    NULL, runs.runs, runs.count, cx + cell_pad, cx + col_w[c] - cell_pad, 0,
                                    doc->style.font, doc->style.font_mono, doc->style.base_size, doc->style.fg_col,
                                    doc->style.link_col, doc->style.code_bg_col, r == 0
                                );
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
                            layout_block_text(
                                doc, rl + cells[c].start, cells[c].len, cx + cell_pad, cx + col_w[c] - cell_pad,
                                row_y + cell_pad / 2, doc->style.base_size, r == 0
                            );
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
                y = row_y + 10;
                li = body_end - 1;  // Loop's `li++` moves past the last body row.
                continue;
            }
        }

        // Plain paragraph text (default).
        if (para.len > 0) {
            sb_append(&para, " ", 1);
        }
        sb_append(&para, trimmed, tlen);
    }

    flush_paragraph(doc, &para, &in_quote, margin_x, content_right, &y);
    sb_free(&para);
    free(lines);
    free(src);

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
        pax_buf_destroy(doc->images[i]);
        free(doc->images[i]);
    }
    free(doc->images);
    free(doc);
}

int md_document_height(md_document_t const* doc) {
    return doc->content_height;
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
        pax_recti const* b = &doc->links[i].bounds;
        int top = b->y, bottom = b->y + b->h;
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

void md_document_draw(
    md_document_t const* doc, pax_buf_t* buf, int dst_x, int dst_y, int scroll_y, int view_height,
    pax_col_t highlight_col, ptrdiff_t highlighted_link
) {
    if (highlighted_link >= 0 && (size_t)highlighted_link < doc->link_count) {
        pax_recti const* b = &doc->links[highlighted_link].bounds;
        pax_draw_rect(
            buf, highlight_col, dst_x + b->x - 3, dst_y + (b->y - scroll_y) - 2, b->w + 6, b->h + 4
        );
    }

    for (size_t i = 0; i < doc->op_count; i++) {
        draw_op_t const* op = &doc->ops[i];
        int y0 = op->y - scroll_y;
        int y1 = y0 + (op->h > 0 ? op->h : 1);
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
                pax_draw_text(buf, op->color, op->font, op->font_size, sx, sy, op->text);
                if (op->bold) {
                    pax_draw_text(buf, op->color, op->font, op->font_size, sx + 1, sy, op->text);
                }
                if (op->strike) {
                    pax_simple_rect(buf, op->color, sx, sy + op->h / 2, op->w, 1);
                }
                break;
        }
    }
}
