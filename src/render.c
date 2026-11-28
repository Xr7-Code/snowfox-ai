#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <wchar.h>
#include <wctype.h>

#include "render.h"
#include "parser.h"

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} RBuf;

static void rbuf_append(RBuf *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n + 1) cap *= 2;
        char *p = realloc(b->data, cap);
        if (!p) return;
        b->data = p;
        b->cap = cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void rbuf_putc(RBuf *b, char c) {
    rbuf_append(b, &c, 1);
}

/* ── UTF-8 / display width ───────────────────────────────────────────────── */

static size_t utf8_char_bytes(const char *s) {
    if (!s || !*s) return 0;
    unsigned char c = (unsigned char)*s;
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

static int utf8_char_width(const char *s, size_t bytes) {
    if (!s || bytes == 0) return 0;
    mbstate_t st;
    memset(&st, 0, sizeof(st));
    wchar_t wc = 0;
    size_t n = mbrtowc(&wc, s, bytes, &st);
    if (n == (size_t)-1 || n == (size_t)-2 || n == 0) return 1;
    int w = wcwidth(wc);
    if (w < 0) w = 1;
    return w;
}

int render_text_width(const char *s) {
    int total = 0;
    while (s && *s) {
        size_t n = utf8_char_bytes(s);
        int w = utf8_char_width(s, n);
        if (w < 0) w = 1;
        total += w;
        s += n;
    }
    return total;
}

size_t render_fit_bytes(const char *s, int max_cols, int *used_cols) {
    if (used_cols) *used_cols = 0;
    if (!s || max_cols <= 0) return 0;
    size_t bytes = 0;
    int cols = 0;
    while (s[bytes]) {
        size_t n = utf8_char_bytes(s + bytes);
        int w = utf8_char_width(s + bytes, n);
        if (w < 0) w = 1;
        if (cols + w > max_cols) break;
        cols += w;
        bytes += n;
    }
    if (used_cols) *used_cols = cols;
    return bytes;
}

/* ── sanitize (ANSI escapes, control chars, tabs) ────────────────────────── */

char *render_sanitize_dup(const char *in) {
    RBuf out = {0};
    if (!in) return strdup("");
    const unsigned char *p = (const unsigned char *)in;
    while (*p) {
        if (*p == 0x1b) {
            p++;
            if (*p == '[') {
                p++;
                while (*p && !(*p >= 0x40 && *p <= 0x7e)) p++;
                if (*p) p++;
            } else if (*p == ']') {
                p++;
                while (*p && *p != 0x07) {
                    if (*p == 0x1b && p[1] == '\\') { p += 2; break; }
                    p++;
                }
                if (*p == 0x07) p++;
            } else if (*p) {
                p++;
            }
            continue;
        }
        if (*p == '\r') { p++; continue; }
        if (*p == '\t') {
            rbuf_append(&out, "    ", 4);
            p++;
            continue;
        }
        if (*p == '\n') {
            rbuf_putc(&out, '\n');
            p++;
            continue;
        }
        if (*p < 0x20 || *p == 0x7f) { p++; continue; }
        rbuf_putc(&out, (char)*p);
        p++;
    }
    if (!out.data) return strdup("");
    return out.data;
}

/* ── buffer management ───────────────────────────────────────────────────── */

void render_buffer_init(RenderBuffer *b) {
    memset(b, 0, sizeof(*b));
}

static void render_line_free(RenderLine *line) {
    for (int i = 0; i < line->count; i++)
        free(line->spans[i].text);
    free(line->spans);
    line->spans = NULL;
    line->count = line->capacity = 0;
}

void render_buffer_free(RenderBuffer *b) {
    if (!b) return;
    for (int i = 0; i < b->count; i++)
        render_line_free(&b->lines[i]);
    free(b->lines);
    b->lines = NULL;
    b->count = b->capacity = 0;
}

void render_buffer_clear(RenderBuffer *b) {
    if (!b) return;
    for (int i = 0; i < b->count; i++)
        render_line_free(&b->lines[i]);
    b->count = 0;
}

RenderLine *render_buffer_add(RenderBuffer *b) {
    if (b->count >= b->capacity) {
        int cap = b->capacity ? b->capacity * 2 : 64;
        RenderLine *n = realloc(b->lines, (size_t)cap * sizeof(RenderLine));
        if (!n) return NULL;
        b->lines = n;
        b->capacity = cap;
    }
    RenderLine *line = &b->lines[b->count++];
    memset(line, 0, sizeof(*line));
    return line;
}

void render_line_add_nspan(RenderLine *line, const char *text, size_t len,
                           TextStyle style) {
    if (!line || !text || len == 0) return;
    if (line->count >= line->capacity) {
        int cap = line->capacity ? line->capacity * 2 : 4;
        RenderSpan *n = realloc(line->spans, (size_t)cap * sizeof(RenderSpan));
        if (!n) return;
        line->spans = n;
        line->capacity = cap;
    }
    char *copy = malloc(len + 1);
    if (!copy) return;
    memcpy(copy, text, len);
    copy[len] = '\0';
    line->spans[line->count].text = copy;
    line->spans[line->count].style = style;
    line->count++;
}

void render_line_add_span(RenderLine *line, const char *text, TextStyle style) {
    if (text) render_line_add_nspan(line, text, strlen(text), style);
}

void render_buffer_push(RenderBuffer *dst, RenderLine *line) {
    if (!dst || !line) return;
    if (dst->count >= dst->capacity) {
        int cap = dst->capacity ? dst->capacity * 2 : 64;
        RenderLine *n = realloc(dst->lines, (size_t)cap * sizeof(RenderLine));
        if (!n) return;
        dst->lines = n;
        dst->capacity = cap;
    }
    dst->lines[dst->count++] = *line;
    memset(line, 0, sizeof(*line));
}

void render_buffer_remove_from(RenderBuffer *b, int index) {
    if (!b || index < 0) return;
    if (index > b->count) index = b->count;
    for (int i = index; i < b->count; i++)
        render_line_free(&b->lines[i]);
    b->count = index;
}

/* ── styled spans and tokens ─────────────────────────────────────────────── */

typedef struct {
    char *text;
    TextStyle style;
} TmpSpan;

typedef struct {
    TmpSpan *v;
    int n;
    int cap;
} SpanList;

typedef struct {
    char *text;
    TextStyle style;
    int is_space;
} Token;

typedef struct {
    Token *v;
    int n;
    int cap;
} TokenList;

static void spanlist_add_n(SpanList *l, const char *s, size_t n, TextStyle style) {
    if (!s || n == 0) return;
    if (l->n >= l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        TmpSpan *v = realloc(l->v, (size_t)cap * sizeof(TmpSpan));
        if (!v) return;
        l->v = v;
        l->cap = cap;
    }
    char *copy = malloc(n + 1);
    if (!copy) return;
    memcpy(copy, s, n);
    copy[n] = '\0';
    l->v[l->n].text = copy;
    l->v[l->n].style = style;
    l->n++;
}

static void spanlist_add(SpanList *l, const char *s, TextStyle style) {
    if (s) spanlist_add_n(l, s, strlen(s), style);
}

static void spanlist_free(SpanList *l) {
    for (int i = 0; i < l->n; i++) free(l->v[i].text);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

static void tokenlist_add(TokenList *l, const char *s, size_t n,
                          TextStyle style, int is_space) {
    if (!s || n == 0) return;
    if (l->n >= l->cap) {
        int cap = l->cap ? l->cap * 2 : 32;
        Token *v = realloc(l->v, (size_t)cap * sizeof(Token));
        if (!v) return;
        l->v = v;
        l->cap = cap;
    }
    char *copy = malloc(n + 1);
    if (!copy) return;
    memcpy(copy, s, n);
    copy[n] = '\0';
    l->v[l->n].text = copy;
    l->v[l->n].style = style;
    l->v[l->n].is_space = is_space;
    l->n++;
}

static void tokenlist_free(TokenList *l) {
    for (int i = 0; i < l->n; i++) free(l->v[i].text);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

static void spans_to_tokens(const SpanList *spans, TokenList *tokens) {
    for (int i = 0; i < spans->n; i++) {
        const char *s = spans->v[i].text;
        TextStyle style = spans->v[i].style;
        size_t start = 0;
        while (s[start]) {
            int space = (s[start] == ' ' || s[start] == '\t');
            size_t end = start;
            while (s[end]) {
                int sp = (s[end] == ' ' || s[end] == '\t');
                if (sp != space) break;
                end++;
            }
            tokenlist_add(tokens, s + start, end - start, style, space);
            start = end;
        }
    }
}

/* ── inline Markdown ─────────────────────────────────────────────────────── */

static void parse_inline(const char *line, SpanList *out);

static void add_before(SpanList *out, const char *line, size_t start, size_t end,
                       TextStyle style) {
    if (end > start) spanlist_add_n(out, line + start, end - start, style);
}

static int find_marker(const char *s, const char *marker) {
    const char *p = strstr(s, marker);
    return p ? (int)(p - s) : -1;
}

static void parse_inline(const char *line, SpanList *out) {
    if (!line) return;
    size_t i = 0, text_start = 0;

    while (line[i]) {
        if (line[i] == '\\' && line[i + 1]) {
            add_before(out, line, text_start, i, STYLE_NORMAL);
            spanlist_add_n(out, line + i + 1, 1, STYLE_NORMAL);
            i += 2;
            text_start = i;
            continue;
        }

        if (line[i] == '`') {
            int run = 0;
            while (line[i + run] == '`') run++;
            char marker[16];
            if (run > 15) run = 15;
            memset(marker, '`', (size_t)run);
            marker[run] = '\0';
            int rel = find_marker(line + i + run, marker);
            if (rel >= 0) {
                add_before(out, line, text_start, i, STYLE_NORMAL);
                const char *content = line + i + run;
                size_t clen = (size_t)rel;
                if (clen >= 2 && content[0] == ' ' && content[clen - 1] == ' ') {
                    content++;
                    clen -= 2;
                }
                spanlist_add_n(out, content, clen, STYLE_INLINE_CODE);
                i = i + (size_t)run + (size_t)rel + (size_t)run;
                text_start = i;
                continue;
            }
        }

        if (line[i] == '*' && line[i + 1] == '*') {
            int rel = find_marker(line + i + 2, "**");
            if (rel >= 0) {
                add_before(out, line, text_start, i, STYLE_NORMAL);
                spanlist_add_n(out, line + i + 2, (size_t)rel, STYLE_BOLD);
                i += 2 + (size_t)rel + 2;
                text_start = i;
                continue;
            }
        }

        if (line[i] == '_' && line[i + 1] == '_') {
            int rel = find_marker(line + i + 2, "__");
            if (rel >= 0) {
                add_before(out, line, text_start, i, STYLE_NORMAL);
                spanlist_add_n(out, line + i + 2, (size_t)rel, STYLE_BOLD);
                i += 2 + (size_t)rel + 2;
                text_start = i;
                continue;
            }
        }

        if (line[i] == '~' && line[i + 1] == '~') {
            int rel = find_marker(line + i + 2, "~~");
            if (rel >= 0) {
                add_before(out, line, text_start, i, STYLE_NORMAL);
                spanlist_add_n(out, line + i + 2, (size_t)rel, STYLE_DIM);
                i += 2 + (size_t)rel + 2;
                text_start = i;
                continue;
            }
        }

        if (line[i] == '*') {
            int prev_ok = (i == 0 || !isalnum((unsigned char)line[i - 1]));
            int next_ok = line[i + 1] && !isspace((unsigned char)line[i + 1]);
            if (prev_ok && next_ok) {
                int rel = find_marker(line + i + 1, "*");
                if (rel > 0) {
                    add_before(out, line, text_start, i, STYLE_NORMAL);
                    spanlist_add_n(out, line + i + 1, (size_t)rel, STYLE_ITALIC);
                    i += 1 + (size_t)rel + 1;
                    text_start = i;
                    continue;
                }
            }
        }

        if (line[i] == '_') {
            int prev_ok = (i == 0 || !isalnum((unsigned char)line[i - 1]));
            int next_ok = line[i + 1] && !isspace((unsigned char)line[i + 1]);
            if (prev_ok && next_ok) {
                const char *close = strchr(line + i + 1, '_');
                if (close && (close[1] == '\0' || !isalnum((unsigned char)close[1]))) {
                    size_t rel = (size_t)(close - (line + i + 1));
                    add_before(out, line, text_start, i, STYLE_NORMAL);
                    spanlist_add_n(out, line + i + 1, rel, STYLE_ITALIC);
                    i += 1 + rel + 1;
                    text_start = i;
                    continue;
                }
            }
        }

        if (line[i] == '[') {
            const char *close = strstr(line + i + 1, "](");
            if (close) {
                const char *end = strchr(close + 2, ')');
                if (end) {
                    add_before(out, line, text_start, i, STYLE_NORMAL);
                    size_t text_len = (size_t)(close - (line + i + 1));
                    spanlist_add_n(out, line + i + 1, text_len, STYLE_LINK);
                    size_t url_len = (size_t)(end - (close + 2));
                    if (url_len > 0) {
                        spanlist_add(out, " (", STYLE_DIM);
                        spanlist_add_n(out, close + 2, url_len, STYLE_DIM);
                        spanlist_add(out, ")", STYLE_DIM);
                    }
                    i = (size_t)(end - line) + 1;
                    text_start = i;
                    continue;
                }
            }
        }

        i++;
    }
    add_before(out, line, text_start, i, STYLE_NORMAL);
}

static void force_style(SpanList *spans, TextStyle style) {
    for (int i = 0; i < spans->n; i++)
        spans->v[i].style = style;
}

static void quote_style(SpanList *spans) {
    for (int i = 0; i < spans->n; i++)
        if (spans->v[i].style == STYLE_NORMAL)
            spans->v[i].style = STYLE_QUOTE;
}

/* ── wrapping ────────────────────────────────────────────────────────────── */

static void trim_line_trailing(RenderLine *line, int prefix_spans) {
    while (line->count > prefix_spans) {
        RenderSpan *s = &line->spans[line->count - 1];
        size_t n = strlen(s->text);
        while (n > 0 && (s->text[n - 1] == ' ' || s->text[n - 1] == '\t'))
            s->text[--n] = '\0';
        if (n == 0) {
            free(s->text);
            line->count--;
        } else {
            break;
        }
    }
}

static RenderLine *begin_wrap_line(RenderBuffer *out, const char *prefix,
                                   TextStyle prefix_style, int *cols) {
    RenderLine *line = render_buffer_add(out);
    *cols = 0;
    if (prefix && *prefix) {
        render_line_add_span(line, prefix, prefix_style);
        *cols = render_text_width(prefix);
    }
    return line;
}

static void wrap_spans(RenderBuffer *out, SpanList *spans, int width,
                       const char *first_prefix, const char *cont_prefix,
                       TextStyle prefix_style, int preserve_ws) {
    if (width < 8) width = 8;

    if (!spans || spans->n == 0) {
        render_buffer_add(out);
        return;
    }

    TokenList tokens = {0};
    spans_to_tokens(spans, &tokens);
    if (tokens.n == 0) {
        render_buffer_add(out);
        tokenlist_free(&tokens);
        return;
    }

    const char *prefix = first_prefix ? first_prefix : "";
    const char *cont = cont_prefix ? cont_prefix : "";
    int prefix_spans = (*prefix) ? 1 : 0;
    int cols = 0;
    int content = 0;
    RenderLine *line = begin_wrap_line(out, prefix, prefix_style, &cols);
    if (!line) { tokenlist_free(&tokens); return; }

    for (int i = 0; i < tokens.n; i++) {
        Token *t = &tokens.v[i];
        int tw = render_text_width(t->text);

        if (t->is_space && !preserve_ws) {
            if (!content) continue;
            if (cols + tw <= width) {
                render_line_add_span(line, t->text, t->style);
                cols += tw;
            } else {
                trim_line_trailing(line, prefix_spans);
                prefix = cont;
                prefix_spans = (*prefix) ? 1 : 0;
                line = begin_wrap_line(out, prefix, prefix_style, &cols);
                content = 0;
            }
            continue;
        }

        if (cols + tw <= width) {
            render_line_add_span(line, t->text, t->style);
            cols += tw;
            content = 1;
            continue;
        }

        if (content) {
            trim_line_trailing(line, prefix_spans);
            prefix = cont;
            prefix_spans = (*prefix) ? 1 : 0;
            line = begin_wrap_line(out, prefix, prefix_style, &cols);
            content = 0;
        }

        if (cols + tw <= width) {
            render_line_add_span(line, t->text, t->style);
            cols += tw;
            content = 1;
            continue;
        }

        const char *p = t->text;
        while (*p) {
            int fit = width - cols;
            if (fit <= 0) {
                trim_line_trailing(line, prefix_spans);
                prefix = cont;
                prefix_spans = (*prefix) ? 1 : 0;
                line = begin_wrap_line(out, prefix, prefix_style, &cols);
                content = 0;
                fit = width - cols;
                if (fit <= 0) fit = 1;
            }
            int used = 0;
            size_t bytes = render_fit_bytes(p, fit, &used);
            if (bytes == 0) {
                bytes = utf8_char_bytes(p);
                used = utf8_char_width(p, bytes);
                if (used <= 0) used = 1;
            }
            render_line_add_nspan(line, p, bytes, t->style);
            cols += used;
            content = 1;
            p += bytes;
            if (*p) {
                trim_line_trailing(line, prefix_spans);
                prefix = cont;
                prefix_spans = (*prefix) ? 1 : 0;
                line = begin_wrap_line(out, prefix, prefix_style, &cols);
                content = 0;
            }
        }
    }

    trim_line_trailing(line, prefix_spans);
    tokenlist_free(&tokens);
}

/* ── plain text rendering ────────────────────────────────────────────────── */

void render_text(const char *text, int width, TextStyle style,
                 const char *first_prefix, const char *cont_prefix,
                 TextStyle prefix_style, RenderBuffer *out) {
    char *clean = render_sanitize_dup(text ? text : "");
    if (!clean) return;

    char *p = clean;
    while (1) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';

        if (*p == '\0') {
            render_buffer_add(out);
        } else {
            SpanList spans = {0};
            spanlist_add(&spans, p, style);
            wrap_spans(out, &spans, width, first_prefix, cont_prefix,
                       prefix_style, 0);
            spanlist_free(&spans);
        }

        if (!nl) break;
        p = nl + 1;
        if (*p == '\0') break;
    }
    free(clean);
}

/* ── Markdown block rendering (implemented below) ────────────────────────── */

static int is_fence_start(const char *line, char *fence_char, int *ticks,
                          const char **info) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '`' && *p != '~') return 0;
    char fc = *p;
    int n = 0;
    while (p[n] == fc) n++;
    if (n < 3) return 0;
    if (fence_char) *fence_char = fc;
    if (ticks) *ticks = n;
    if (info) *info = p + n;
    return 1;
}

static int is_fence_end(const char *line, char fc, int ticks) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    int n = 0;
    while (p[n] == fc) n++;
    if (n < ticks) return 0;
    p += n;
    while (*p == ' ' || *p == '\t') p++;
    return *p == '\0' || *p == '\r';
}

static void add_rule(RenderBuffer *out, int width, TextStyle style) {
    RenderLine *line = render_buffer_add(out);
    if (!line) return;
    char *rule = malloc((size_t)width + 1);
    if (!rule) return;
    int n = width;
    if (n < 1) n = 1;
    for (int i = 0; i < n; i++) rule[i] = '-';
    rule[n] = '\0';
    render_line_add_span(line, rule, style);
    free(rule);
}

static void add_code_header(RenderBuffer *out, int width, const char *lang,
                            const char *path) {
    RenderLine *line = render_buffer_add(out);
    if (!line) return;
    char head[1024];
    if (lang && *lang && path && *path)
        snprintf(head, sizeof(head), "+-- %s  %s ", lang, path);
    else if (lang && *lang)
        snprintf(head, sizeof(head), "+-- %s ", lang);
    else if (path && *path)
        snprintf(head, sizeof(head), "+-- %s ", path);
    else
        snprintf(head, sizeof(head), "+-- code ");

    int used = render_text_width(head);
    if (used > width) {
        int fit = 0;
        size_t bytes = render_fit_bytes(head, width, &fit);
        head[bytes] = '\0';
        used = fit;
    }
    size_t len = strlen(head);
    if (len + (size_t)(width - used) + 1 < sizeof(head)) {
        for (int i = 0; i < width - used; i++)
            head[len + (size_t)i] = '-';
        head[len + (size_t)(width - used)] = '\0';
    }
    render_line_add_span(line, head, STYLE_CODE_HEADER);
}

static void add_code_footer(RenderBuffer *out, int width) {
    RenderLine *line = render_buffer_add(out);
    if (!line) return;
    char head[512];
    int n = width;
    if (n > (int)sizeof(head) - 2) n = (int)sizeof(head) - 2;
    if (n < 1) n = 1;
    for (int i = 0; i < n; i++) head[i] = '-';
    head[n] = '\0';
    render_line_add_span(line, head, STYLE_CODE_HEADER);
}

void render_markdown(const char *text, int width, RenderBuffer *out) {
    if (width < 8) width = 8;
    char *clean = render_sanitize_dup(text ? text : "");
    if (!clean) return;

    int in_code = 0;
    char fence_char = '`';
    int fence_ticks = 3;
    int last_blank = 0;

    char *p = clean;
    while (1) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';

        if (in_code) {
            if (is_fence_end(p, fence_char, fence_ticks)) {
                add_code_footer(out, width);
                in_code = 0;
                last_blank = 0;
            } else {
                SpanList spans = {0};
                spanlist_add(&spans, p, STYLE_CODE);
                wrap_spans(out, &spans, width, "| ", "| ", STYLE_CODE_HEADER, 1);
                spanlist_free(&spans);
            }
        } else {
            char fc = 0;
            int ticks = 0;
            const char *info = NULL;
            if (is_fence_start(p, &fc, &ticks, &info)) {
                char lang[64] = "";
                char path[1024] = "";
                parse_fence_info(info, lang, sizeof(lang), path, sizeof(path));
                add_code_header(out, width, lang, path);
                in_code = 1;
                fence_char = fc;
                fence_ticks = ticks;
                last_blank = 0;
                goto next_line;
            }

            const char *s = p;
            while (*s == ' ' || *s == '\t') s++;

            if (*s == '\0') {
                if (!last_blank) {
                    render_buffer_add(out);
                    last_blank = 1;
                }
                goto next_line;
            }
            last_blank = 0;

            int heading = 0;
            const char *hs = s;
            while (*hs == '#' && heading < 6) { heading++; hs++; }
            if (heading > 0 && (*hs == ' ' || *hs == '\t')) {
                while (*hs == ' ' || *hs == '\t') hs++;
                char *hcopy = strdup(hs);
                if (hcopy) {
                    size_t hn = strlen(hcopy);
                    while (hn > 0 && (hcopy[hn - 1] == '#' ||
                                      isspace((unsigned char)hcopy[hn - 1])))
                        hcopy[--hn] = '\0';
                    SpanList spans = {0};
                    parse_inline(hcopy, &spans);
                    force_style(&spans, STYLE_HEADER);
                    wrap_spans(out, &spans, width, "", "", STYLE_HEADER, 0);
                    spanlist_free(&spans);
                    free(hcopy);
                }
                if (heading == 1) add_rule(out, width, STYLE_DIM);
                goto next_line;
            }

            if (s[0] == '>' ) {
                const char *q = s + 1;
                if (*q == ' ') q++;
                SpanList spans = {0};
                parse_inline(q, &spans);
                quote_style(&spans);
                wrap_spans(out, &spans, width, "| ", "| ", STYLE_QUOTE, 0);
                spanlist_free(&spans);
                goto next_line;
            }

            int all_rule = 1;
            int rule_chars = 0;
            for (const char *r = s; *r; r++) {
                if (*r == '-' || *r == '*' || *r == '_') rule_chars++;
                else if (*r == ' ' || *r == '\t') { }
                else { all_rule = 0; break; }
            }
            if (all_rule && rule_chars >= 3) {
                add_rule(out, width, STYLE_DIM);
                goto next_line;
            }

            const char *content = s;
            int indent = 0;
            const char *q = s;
            while (*q == ' ') { indent++; q++; }

            char prefix[64] = "";
            char cont[64] = "";
            int is_list = 0;

            if ((q[0] == '-' || q[0] == '*' || q[0] == '+') &&
                (q[1] == ' ' || q[1] == '\t')) {
                content = q + 2;
                const char *task = content;
                while (*task == ' ') task++;
                const char *bullet = "- ";
                if (task[0] == '[' && task[1] != '\0' && task[2] == ']' &&
                    (task[3] == ' ' || task[3] == '\t')) {
                    if (task[1] == 'x' || task[1] == 'X') bullet = "[x] ";
                    else bullet = "[ ] ";
                    content = task + 4;
                } else {
                    bullet = "* ";
                }
                int spaces = indent;
                if (spaces > 20) spaces = 20;
                snprintf(prefix, sizeof(prefix), "%*s%s", spaces, "", bullet);
                snprintf(cont, sizeof(cont), "%*s  ", spaces, "");
                is_list = 1;
            } else {
                const char *d = q;
                int digits = 0;
                while (isdigit((unsigned char)d[digits])) digits++;
                if (digits > 0 && (d[digits] == '.' || d[digits] == ')') &&
                    (d[digits + 1] == ' ' || d[digits + 1] == '\t')) {
                    int marker_len = digits + 2;
                    content = d + digits + 2;
                    int spaces = indent;
                    if (spaces > 20) spaces = 20;
                    snprintf(prefix, sizeof(prefix), "%*s%.*s ", spaces, "",
                             digits + 1, d);
                    snprintf(cont, sizeof(cont), "%*s%*s", spaces, "",
                             marker_len, "");
                    is_list = 1;
                }
            }

            SpanList spans = {0};
            parse_inline(content, &spans);
            if (is_list) {
                for (int i = 0; i < spans.n; i++)
                    if (spans.v[i].style == STYLE_NORMAL)
                        spans.v[i].style = STYLE_NORMAL;
                wrap_spans(out, &spans, width, prefix, cont, STYLE_BULLET, 0);
            } else {
                wrap_spans(out, &spans, width, "", "", STYLE_NORMAL, 0);
            }
            spanlist_free(&spans);
        }

next_line:
        if (!nl) break;
        p = nl + 1;
        if (*p == '\0') break;
    }

    if (in_code) add_code_footer(out, width);
    free(clean);
}
