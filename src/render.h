#ifndef RENDER_H
#define RENDER_H

#include <stddef.h>

typedef enum {
    STYLE_NORMAL = 0,
    STYLE_USER,
    STYLE_AI,
    STYLE_HEADER,
    STYLE_BOLD,
    STYLE_ITALIC,
    STYLE_CODE,
    STYLE_CODE_HEADER,
    STYLE_INLINE_CODE,
    STYLE_BULLET,
    STYLE_QUOTE,
    STYLE_LINK,
    STYLE_DIM,
    STYLE_SYSTEM,
    STYLE_ERROR,
    STYLE_TOOL
} TextStyle;

typedef struct {
    char *text;
    TextStyle style;
} RenderSpan;

typedef struct {
    RenderSpan *spans;
    int count;
    int capacity;
} RenderLine;

typedef struct {
    RenderLine *lines;
    int count;
    int capacity;
} RenderBuffer;

void render_buffer_init(RenderBuffer *b);
void render_buffer_free(RenderBuffer *b);
void render_buffer_clear(RenderBuffer *b);

RenderLine *render_buffer_add(RenderBuffer *b);
void render_line_add_span(RenderLine *line, const char *text, TextStyle style);
void render_line_add_nspan(RenderLine *line, const char *text, size_t len,
                           TextStyle style);
void render_buffer_push(RenderBuffer *dst, RenderLine *line);
void render_buffer_remove_from(RenderBuffer *b, int index);

int render_text_width(const char *s);
size_t render_fit_bytes(const char *s, int max_cols, int *used_cols);
char *render_sanitize_dup(const char *in);

/*
 * Wraps plain text at word boundaries and appends the visual lines.
 * first_prefix/cont_prefix are optional (e.g. "  " for indentation).
 */
void render_text(const char *text, int width, TextStyle style,
                 const char *first_prefix, const char *cont_prefix,
                 TextStyle prefix_style, RenderBuffer *out);

/* Renders Markdown, including fenced code blocks, headings, lists etc. */
void render_markdown(const char *text, int width, RenderBuffer *out);

#endif
