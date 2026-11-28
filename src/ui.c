#include <ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <dirent.h>
#include <wchar.h>

#include "ui.h"
#include "render.h"
#include "parser.h"
#include "ai.h"
#include "config.h"
#include "safety.h"

#define MAX_INPUT_LEN        (256 * 1024)
#define MAX_HISTORY          200
#define MAX_CONTEXTS         16
#define MAX_TOOL_ROUNDS      4
#define TOOL_OUTPUT_LIMIT    (48 * 1024)
#define CONTEXT_MAX_BYTES    (512 * 1024)
#define STREAM_REDRAW_MS     45

#define CP_USER   1
#define CP_AI     2
#define CP_CODE   3
#define CP_HEADER 4
#define CP_ERROR  5
#define CP_LINK   6
#define CP_STATUS 7
#define CP_INFO   8
#define CP_BORDER 9
#define CP_TOOL   10

typedef enum {
    MSG_USER,
    MSG_ASSISTANT,
    MSG_SYSTEM,
    MSG_TOOL,
    MSG_RAW
} MsgKind;

typedef struct {
    char *text;
    MsgKind kind;
    char *label;
    time_t when;
} ChatMessage;

typedef struct {
    ChatMessage *items;
    int count;
    int capacity;
} ChatLog;

typedef struct {
    size_t start;
    size_t end;
} VisualLine;

static WINDOW *g_chat_win = NULL;
static WINDOW *g_input_win = NULL;
static WINDOW *g_info_win = NULL;
static WINDOW *g_status_win = NULL;
static int g_chat_h = 0, g_input_h = 0;
static int g_term_w = 0, g_term_h = 0;

static ChatLog g_log;
static RenderBuffer g_rendered;
static int g_rendered_width = 0;
static int g_render_dirty = 1;
static int g_view_top = 0;
static int g_follow = 1;

static char *g_input = NULL;
static size_t g_input_len = 0, g_input_cap = 0, g_cursor = 0;
static int g_input_scroll = 0;
static char *g_history[MAX_HISTORY];
static int g_history_count = 0, g_history_pos = 0;
static char *g_history_draft = NULL;

static AiContext g_ctx;
static char g_cwd[PATH_MAX];
static char g_contexts[MAX_CONTEXTS][PATH_MAX];
static int g_context_count = 0;
static char g_status[512] = "Ready";
static int g_auto_apply = 0;
static int g_quit = 0;
static int g_stream_msg = -1;
static int g_tool_round = 0;
static int g_has_timeout = 0;
static long long g_last_stream_draw = 0;

/* functions implemented in the following sections */
static void render_all(void);
static void layout_windows(void);
static void draw_chat(void);
static void draw_input(void);
static void draw_info(void);
static void draw_status(void);
static void chat_add(MsgKind kind, const char *label, const char *text);
static void chat_addf(MsgKind kind, const char *label, const char *fmt, ...);
static void chat_append_last(const char *text);
static void chat_clear(void);
static void chat_free(void);
static void mark_dirty(void);
static void set_status(const char *fmt, ...);
static void input_reset(void);
static void handle_submit(void);
static void send_to_ai(const char *prompt);
static int confirm_popup(const char *title, const char *body, const char *prompt);
static int popup_text(const char *title, const char *initial, int masked,
                      char *out, size_t outsz);
static int popup_menu(const char *title, const char *hint, const char **items,
                      int count, int selected);
static void provider_menu(void);
static void handle_command(const char *line);
static void open_editor(const char *path);
static int load_saved_contexts(void);
static void save_contexts(void);
static char *build_system_prompt(void);
static void execute_tool_actions(const char *response, int *did_something,
                                 char **tool_result);
static int execute_shell(const char *cmd, char **output, int *exit_code);
static int write_file_safe(const char *path, const char *content,
                           char *err, size_t errsz);
static void context_use(const char *name);
static void context_list(void);
static void context_new(const char *name);
static void context_edit(const char *name);
static void context_remove(const char *name);
static void context_show(const char *name);
static void context_off(const char *name);
static void api_prompt(void);
static void model_prompt(const char *filter);
static void baseurl_prompt(void);
static void model_set(const char *name);
static void provider_add_flow(void);
static void cd_command(const char *path);
static void run_user_command(const char *cmd);
static void add_system(const char *fmt, ...);

/* ── small utilities ─────────────────────────────────────────────────────── */

static char *xstrdup(const char *s) {
    if (!s) s = "";
    char *p = strdup(s);
    return p;
}

static void copy_str(char *dst, size_t size, const char *src) {
    if (!dst || size == 0) return;
    if (!src) src = "";
    snprintf(dst, size, "%s", src);
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static const char *base_name(const char *path) {
    if (!path) return "";
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static void base_no_ext(const char *path, char *out, size_t outsz) {
    const char *b = base_name(path);
    copy_str(out, outsz, b);
    char *dot = strrchr(out, '.');
    if (dot && dot != out) *dot = '\0';
}

static void mkdir_p(const char *path) {
    if (!path || !*path) return;
    char tmp[PATH_MAX];
    copy_str(tmp, sizeof(tmp), path);
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static char *read_file_dup(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

static void expand_path(const char *in, char *out, size_t outsz) {
    if (!in) in = "";
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char *home = getenv("HOME");
        snprintf(out, outsz, "%s%s", home ? home : "", in + 1);
    } else if (in[0] == '/') {
        copy_str(out, outsz, in);
    } else {
        snprintf(out, outsz, "%s/%s", g_cwd, in);
    }
}

static void normalize_path(const char *in, char *out, size_t outsz) {
    char tmp[PATH_MAX * 2];
    copy_str(tmp, sizeof(tmp), in);
    char *parts[256];
    int n = 0;
    int absolute = (tmp[0] == '/');
    char *save = NULL;
    char *tok = strtok_r(tmp, "/", &save);
    while (tok && n < 256) {
        if (strcmp(tok, ".") == 0 || tok[0] == '\0') {
            /* skip */
        } else if (strcmp(tok, "..") == 0) {
            if (n > 0) n--;
            else if (!absolute) parts[n++] = tok;
        } else {
            parts[n++] = tok;
        }
        tok = strtok_r(NULL, "/", &save);
    }
    size_t pos = 0;
    if (absolute && pos + 1 < outsz) out[pos++] = '/';
    for (int i = 0; i < n; i++) {
        size_t len = strlen(parts[i]);
        if (pos + len + 2 >= outsz) break;
        if (pos > 0 && out[pos - 1] != '/') out[pos++] = '/';
        memcpy(out + pos, parts[i], len);
        pos += len;
    }
    if (pos == 0) out[pos++] = absolute ? '/' : '.';
    out[pos] = '\0';
}

static int path_within_dir(const char *path, const char *dir) {
    if (!path || !dir || !*dir) return 0;
    size_t n = strlen(dir);
    if (n == 1 && dir[0] == '/') return path[0] == '/';
    if (strncmp(path, dir, n) != 0) return 0;
    return path[n] == '\0' || path[n] == '/';
}

static int path_is_system(const char *path) {
    static const char *dirs[] = {
        "/dev", "/proc", "/sys", "/boot", "/etc", "/usr", "/bin",
        "/sbin", "/lib", "/lib64", "/run", "/var/lib", NULL
    };
    for (int i = 0; dirs[i]; i++) {
        if (path_within_dir(path, dirs[i])) return 1;
    }
    return 0;
}

static void shell_quote(const char *in, char *out, size_t outsz) {
    size_t o = 0;
    if (outsz == 0) return;
    if (o + 1 < outsz) out[o++] = '\'';
    for (const char *p = in ? in : ""; *p && o + 5 < outsz; p++) {
        if (*p == '\'') {
            memcpy(out + o, "'\\''", 4);
            o += 4;
        } else {
            out[o++] = *p;
        }
    }
    if (o + 1 < outsz) out[o++] = '\'';
    out[o] = '\0';
}

static const char *short_path_left(const char *path, int maxw) {
    static char buf[PATH_MAX + 8];
    if (!path) return "";
    if (render_text_width(path) <= maxw || maxw < 4) {
        copy_str(buf, sizeof(buf), path);
        return buf;
    }
    size_t len = strlen(path);
    for (size_t off = 0; off < len; off++) {
        if (render_text_width(path + off) <= maxw - 1) {
            snprintf(buf, sizeof(buf), "\xE2\x80\xA6%s", path + off);
            return buf;
        }
    }
    copy_str(buf, sizeof(buf), path);
    return buf;
}

static size_t ui_char_bytes(const char *s) {
    if (!s || !*s) return 0;
    unsigned char c = (unsigned char)*s;
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

static int ui_char_width(const char *s) {
    if (!s || !*s) return 0;
    if (*s == '\t') return 4;
    size_t n = ui_char_bytes(s);
    mbstate_t st;
    memset(&st, 0, sizeof(st));
    wchar_t wc = 0;
    size_t r = mbrtowc(&wc, s, n, &st);
    if (r == (size_t)-1 || r == (size_t)-2 || r == 0) return 1;
    int w = wcwidth(wc);
    return w < 0 ? 1 : w;
}

static int ui_text_width(const char *s, size_t len) {
    int w = 0;
    size_t i = 0;
    while (i < len) {
        int cw = ui_char_width(s + i);
        if (cw < 0) cw = 1;
        w += cw;
        i += ui_char_bytes(s + i);
    }
    return w;
}

/* ── colors / styles ─────────────────────────────────────────────────────── */

static void init_colors(void) {
    if (!has_colors()) return;
    start_color();
    use_default_colors();
    init_pair(CP_USER,   COLOR_CYAN,    -1);
    init_pair(CP_AI,     COLOR_GREEN,   -1);
    init_pair(CP_CODE,   COLOR_YELLOW,  -1);
    init_pair(CP_HEADER, COLOR_MAGENTA, -1);
    init_pair(CP_ERROR,  COLOR_RED,     -1);
    init_pair(CP_LINK,   COLOR_BLUE,    -1);
    init_pair(CP_STATUS, COLOR_WHITE,   COLOR_BLUE);
    init_pair(CP_INFO,   COLOR_BLACK,   COLOR_CYAN);
    init_pair(CP_BORDER, COLOR_CYAN,    -1);
    init_pair(CP_TOOL,   COLOR_BLUE,    -1);
}

static int style_attr(TextStyle style) {
    switch (style) {
        case STYLE_USER:        return COLOR_PAIR(CP_USER) | A_BOLD;
        case STYLE_AI:          return COLOR_PAIR(CP_AI) | A_BOLD;
        case STYLE_HEADER:      return COLOR_PAIR(CP_HEADER) | A_BOLD;
        case STYLE_BOLD:        return A_BOLD;
#ifdef A_ITALIC
        case STYLE_ITALIC:      return A_ITALIC;
#else
        case STYLE_ITALIC:      return A_DIM;
#endif
        case STYLE_CODE:        return COLOR_PAIR(CP_CODE);
        case STYLE_CODE_HEADER: return COLOR_PAIR(CP_CODE) | A_BOLD;
        case STYLE_INLINE_CODE: return COLOR_PAIR(CP_CODE) | A_BOLD;
        case STYLE_BULLET:      return COLOR_PAIR(CP_USER);
        case STYLE_QUOTE:       return COLOR_PAIR(CP_LINK) | A_DIM;
        case STYLE_LINK:        return COLOR_PAIR(CP_LINK) | A_UNDERLINE;
        case STYLE_DIM:         return A_DIM;
        case STYLE_SYSTEM:      return COLOR_PAIR(CP_LINK);
        case STYLE_ERROR:       return COLOR_PAIR(CP_ERROR) | A_BOLD;
        case STYLE_TOOL:        return COLOR_PAIR(CP_TOOL) | A_DIM;
        default:                return A_NORMAL;
    }
}

/* ── chat log ────────────────────────────────────────────────────────────── */

static void chat_add(MsgKind kind, const char *label, const char *text) {
    if (g_log.count >= g_log.capacity) {
        int cap = g_log.capacity ? g_log.capacity * 2 : 32;
        ChatMessage *n = realloc(g_log.items, (size_t)cap * sizeof(ChatMessage));
        if (!n) return;
        g_log.items = n;
        g_log.capacity = cap;
    }
    ChatMessage *m = &g_log.items[g_log.count++];
    m->text = xstrdup(text ? text : "");
    m->kind = kind;
    m->label = label ? xstrdup(label) : NULL;
    m->when = time(NULL);
    g_render_dirty = 1;
}

static void chat_addf(MsgKind kind, const char *label, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    char *buf = malloc((size_t)n + 1);
    if (!buf) { va_end(ap2); return; }
    vsnprintf(buf, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    chat_add(kind, label, buf);
    free(buf);
}

static void chat_append_last(const char *text) {
    if (!text || g_log.count == 0) return;
    ChatMessage *m = &g_log.items[g_log.count - 1];
    size_t old = strlen(m->text);
    size_t add = strlen(text);
    char *n = realloc(m->text, old + add + 1);
    if (!n) return;
    m->text = n;
    memcpy(m->text + old, text, add + 1);
    g_render_dirty = 1;
}

static void chat_clear(void) {
    for (int i = 0; i < g_log.count; i++) {
        free(g_log.items[i].text);
        free(g_log.items[i].label);
    }
    g_log.count = 0;
    g_view_top = 0;
    g_follow = 1;
    g_render_dirty = 1;
}

static void chat_free(void) {
    chat_clear();
    free(g_log.items);
    g_log.items = NULL;
    g_log.capacity = 0;
}

static void mark_dirty(void) {
    g_render_dirty = 1;
}

static int chat_inner_width(void) {
    if (g_chat_win) {
        int w = getmaxx(g_chat_win) - 2;
        return w > 10 ? w : 10;
    }
    return COLS > 12 ? COLS - 2 : 10;
}

static int chat_visible_height(void) {
    int h = g_chat_h - 2;
    return h > 0 ? h : 1;
}

static void add_header_line(const char *label, time_t when, TextStyle style) {
    RenderLine *line = render_buffer_add(&g_rendered);
    if (!line) return;
    char tbuf[32] = "";
    struct tm tmv;
    if (localtime_r(&when, &tmv))
        strftime(tbuf, sizeof(tbuf), "%H:%M", &tmv);
    render_line_add_span(line, "\xE2\x96\x8C ", style);
    render_line_add_span(line, label ? label : "?", style);
    if (tbuf[0]) {
        render_line_add_span(line, "  ", STYLE_DIM);
        render_line_add_span(line, tbuf, STYLE_DIM);
    }
}

static void push_tmp(RenderBuffer *tmp) {
    for (int i = 0; i < tmp->count; i++)
        render_buffer_push(&g_rendered, &tmp->lines[i]);
    render_buffer_free(tmp);
}

static void chat_build_rendered(void) {
    render_buffer_clear(&g_rendered);
    int width = chat_inner_width();
    if (width < 10) width = 10;

    for (int i = 0; i < g_log.count; i++) {
        ChatMessage *m = &g_log.items[i];
        if (i > 0) render_buffer_add(&g_rendered);

        RenderBuffer tmp;
        render_buffer_init(&tmp);

        switch (m->kind) {
            case MSG_USER:
                add_header_line(m->label ? m->label : "You", m->when, STYLE_USER);
                render_text(m->text, width, STYLE_NORMAL, "  ", "  ",
                            STYLE_DIM, &tmp);
                push_tmp(&tmp);
                break;
            case MSG_ASSISTANT:
                add_header_line(m->label ? m->label : "AI", m->when, STYLE_AI);
                if (!m->text[0]) {
                    RenderLine *line = render_buffer_add(&g_rendered);
                    render_line_add_span(line, "  ...", STYLE_DIM);
                } else {
                    render_markdown(m->text, width, &tmp);
                    push_tmp(&tmp);
                }
                break;
            case MSG_SYSTEM:
                render_text(m->text, width, STYLE_SYSTEM, "  ", "  ",
                            STYLE_SYSTEM, &tmp);
                push_tmp(&tmp);
                break;
            case MSG_TOOL: {
                char label[128];
                snprintf(label, sizeof(label), "Tool%s%s",
                         m->label && m->label[0] ? " · " : "",
                         m->label && m->label[0] ? m->label : "");
                add_header_line(label, m->when, STYLE_TOOL);
                render_text(m->text, width, STYLE_DIM, "  ", "  ",
                            STYLE_DIM, &tmp);
                push_tmp(&tmp);
                break;
            }
            case MSG_RAW:
                render_markdown(m->text, width, &tmp);
                push_tmp(&tmp);
                break;
        }
    }

    g_rendered_width = width;
    g_render_dirty = 0;
    int max_top = g_rendered.count > chat_visible_height()
                      ? g_rendered.count - chat_visible_height() : 0;
    if (g_follow) g_view_top = max_top;
    if (g_view_top > max_top) g_view_top = max_top;
    if (g_view_top < 0) g_view_top = 0;
}

static void chat_scroll(int delta) {
    if (g_render_dirty) chat_build_rendered();
    int max_top = g_rendered.count > chat_visible_height()
                      ? g_rendered.count - chat_visible_height() : 0;
    if (delta < 0) g_follow = 0;
    g_view_top += delta;
    if (g_view_top < 0) g_view_top = 0;
    if (g_view_top >= max_top) {
        g_view_top = max_top;
        g_follow = 1;
    } else {
        g_follow = 0;
    }
    draw_chat();
}

/* ── windows and drawing ─────────────────────────────────────────────────── */

static void draw_border(WINDOW *w, const char *title, const char *right_hint) {
    if (!w) return;
    int h = getmaxy(w), width = getmaxx(w);
    werase(w);
    if (h < 2 || width < 2) return;
    wattron(w, COLOR_PAIR(CP_BORDER));
    box(w, 0, 0);
    wattroff(w, COLOR_PAIR(CP_BORDER));

    if (title && *title && width > (int)strlen(title) + 4) {
        wattron(w, COLOR_PAIR(CP_BORDER) | A_BOLD);
        mvwprintw(w, 0, 2, "%s", title);
        wattroff(w, COLOR_PAIR(CP_BORDER) | A_BOLD);
    }
    if (right_hint && *right_hint) {
        int hw = render_text_width(right_hint);
        if (hw + 4 < width - (int)strlen(title ? title : "") - 2) {
            wattron(w, COLOR_PAIR(CP_BORDER) | A_DIM);
            mvwprintw(w, 0, width - hw - 2, "%s", right_hint);
            wattroff(w, COLOR_PAIR(CP_BORDER) | A_DIM);
        }
    }
}

static char *sanitize_inline_dup(const char *s) {
    char *clean = render_sanitize_dup(s ? s : "");
    if (!clean) return NULL;
    for (char *p = clean; *p; p++) {
        if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
    }
    return clean;
}

static int draw_clipped(WINDOW *w, int y, int x, const char *s, int maxw,
                        int attr) {
    if (!w || !s || maxw <= 0) return 0;
    char *clean = sanitize_inline_dup(s);
    if (!clean) return 0;
    int used = 0;
    size_t bytes = render_fit_bytes(clean, maxw, &used);
    if (bytes > 0) {
        wattrset(w, attr);
        mvwaddnstr(w, y, x, clean, (int)bytes);
        wattrset(w, A_NORMAL);
    }
    free(clean);
    return used;
}

static void draw_render_line(WINDOW *w, int y, RenderLine *line, int maxw) {
    if (!w || !line) return;
    wmove(w, y, 1);
    int remaining = maxw;
    for (int i = 0; i < line->count && remaining > 0; i++) {
        RenderSpan *span = &line->spans[i];
        int used = 0;
        size_t bytes = render_fit_bytes(span->text, remaining, &used);
        if (bytes == 0) break;
        wattrset(w, style_attr(span->style));
        waddnstr(w, span->text, (int)bytes);
        wattrset(w, A_NORMAL);
        remaining -= used;
    }
}

static void draw_chat(void) {
    if (!g_chat_win) return;
    if (g_render_dirty || g_rendered_width != chat_inner_width())
        chat_build_rendered();

    int h = getmaxy(g_chat_win);
    int width = getmaxx(g_chat_win);
    int inner_h = h - 2;
    int inner_w = width - 2;
    if (inner_h < 1) inner_h = 1;
    if (inner_w < 1) inner_w = 1;

    int max_top = g_rendered.count > inner_h ? g_rendered.count - inner_h : 0;
    if (g_follow) g_view_top = max_top;
    if (g_view_top > max_top) g_view_top = max_top;
    if (g_view_top < 0) g_view_top = 0;

    werase(g_chat_win);
    draw_border(g_chat_win, " SnowFox AI ", NULL);

    int row = 1;
    for (int i = g_view_top; i < g_rendered.count && row <= inner_h; i++, row++)
        draw_render_line(g_chat_win, row, &g_rendered.lines[i], inner_w);

    if (width > 30) {
        int pct = g_rendered.count > 0
                      ? (g_view_top + inner_h) * 100 / g_rendered.count : 100;
        if (pct > 100) pct = 100;
        if (pct < 0) pct = 0;
        wattron(g_chat_win, COLOR_PAIR(CP_BORDER) | A_DIM);
        mvwprintw(g_chat_win, 0, width - 8, " %3d%% ", pct);
        wattroff(g_chat_win, COLOR_PAIR(CP_BORDER) | A_DIM);
    }
    wrefresh(g_chat_win);
}

static void input_visual_lines(const char *text, size_t len, int width,
                               VisualLine **out, int *out_count);

static void input_cursor_line_col(const char *text, size_t len, size_t cursor,
                                  int width, int *line_out, int *col_out) {
    VisualLine *lines = NULL;
    int count = 0;
    input_visual_lines(text, len, width, &lines, &count);

    /*
     * Visual lines share a boundary at soft wraps.  Prefer the later line
     * when the cursor sits exactly on that boundary, otherwise typing at the
     * end of a wrapped line would draw the cursor one column past the edge.
     */
    int line = 0;
    for (int i = 0; i < count; i++) {
        if (cursor < lines[i].start) break;
        line = i;
        if (cursor < lines[i].end) break;
    }
    if (line < 0) line = 0;
    size_t seg_end = cursor < lines[line].end ? cursor : lines[line].end;
    int col = ui_text_width(text + lines[line].start,
                            seg_end > lines[line].start
                                ? seg_end - lines[line].start : 0);
    if (line_out) *line_out = line;
    if (col_out) *col_out = col;
    free(lines);
}

static size_t input_byte_at_col(const char *text, VisualLine line, int col) {
    size_t i = line.start;
    int cur = 0;
    while (i < line.end) {
        int w = ui_char_width(text + i);
        if (cur + w > col) return i;
        cur += w;
        i += ui_char_bytes(text + i);
    }
    return line.end;
}

static int input_vertical_move(int delta) {
    int width = g_term_w - 4;
    if (width < 1) width = 1;
    VisualLine *lines = NULL;
    int count = 0;
    input_visual_lines(g_input, g_input_len, width, &lines, &count);
    int line = 0, col = 0;
    input_cursor_line_col(g_input, g_input_len, g_cursor, width, &line, &col);
    int target = line + delta;
    int ok = 0;
    if (target >= 0 && target < count) {
        g_cursor = input_byte_at_col(g_input, lines[target], col);
        ok = 1;
    }
    free(lines);
    return ok;
}

static int input_line_count(int width) {
    if (width < 1) width = 1;
    VisualLine *lines = NULL;
    int count = 0;
    input_visual_lines(g_input, g_input_len, width, &lines, &count);
    free(lines);
    return count > 0 ? count : 1;
}

static void input_draw_segment(WINDOW *w, size_t start, size_t end, int maxw) {
    if (end <= start || maxw <= 0) return;
    char *tmp = malloc(end - start + 1);
    if (!tmp) return;
    memcpy(tmp, g_input + start, end - start);
    tmp[end - start] = '\0';
    char *clean = render_sanitize_dup(tmp);
    free(tmp);
    if (!clean) return;
    int used = 0;
    size_t bytes = render_fit_bytes(clean, maxw, &used);
    if (bytes > 0) {
        wattrset(w, A_NORMAL);
        waddnstr(w, clean, (int)bytes);
    }
    free(clean);
}

static void draw_input(void) {
    if (!g_input_win) return;
    int h = getmaxy(g_input_win);
    int width = getmaxx(g_input_win);
    int avail = width - 4;
    if (avail < 1) avail = 1;
    int visible = h - 2;
    if (visible < 1) visible = 1;

    werase(g_input_win);
    draw_border(g_input_win, " Prompt ", "Enter send · Ctrl+J newline");

    VisualLine *lines = NULL;
    int count = 0;
    input_visual_lines(g_input, g_input_len, avail, &lines, &count);
    int cur_line = 0, cur_col = 0;
    input_cursor_line_col(g_input, g_input_len, g_cursor, avail,
                          &cur_line, &cur_col);

    if (cur_line < g_input_scroll) g_input_scroll = cur_line;
    if (cur_line >= g_input_scroll + visible)
        g_input_scroll = cur_line - visible + 1;
    if (g_input_scroll < 0) g_input_scroll = 0;
    if (g_input_scroll > count - visible) {
        g_input_scroll = count - visible;
        if (g_input_scroll < 0) g_input_scroll = 0;
    }

    for (int i = g_input_scroll; i < count && i < g_input_scroll + visible; i++) {
        int y = 1 + (i - g_input_scroll);
        wmove(g_input_win, y, 2);
        const char *prefix = (i == 0) ? "> " : "  ";
        wattron(g_input_win, COLOR_PAIR(CP_BORDER) | A_BOLD);
        waddstr(g_input_win, prefix);
        wattroff(g_input_win, COLOR_PAIR(CP_BORDER) | A_BOLD);
        input_draw_segment(g_input_win, lines[i].start, lines[i].end, avail);
    }

    if (g_input_len == 0) {
        wattron(g_input_win, A_DIM);
        mvwprintw(g_input_win, 1, 4, "Ask SnowFox ...");
        wattroff(g_input_win, A_DIM);
    }

    int cy = 1 + (cur_line - g_input_scroll);
    int cx = 4 + cur_col;
    if (cy < 1) cy = 1;
    if (cy > h - 2) cy = h - 2;
    if (cx > width - 2) cx = width - 2;
    wmove(g_input_win, cy, cx);
    free(lines);
    wrefresh(g_input_win);
}

static void draw_info(void) {
    if (!g_info_win) return;
    int width = getmaxx(g_info_win);
    werase(g_info_win);
    wbkgd(g_info_win, COLOR_PAIR(CP_INFO));

    ProviderConfig *p = config_provider_active();
    char model[256];
    if (p)
        snprintf(model, sizeof(model), "%s · %s%s", p->id, p->model,
                 p->api_key[0] ? "" : "  (no key)");
    else
        copy_str(model, sizeof(model), "no provider");

    int x = 1;
    x += draw_clipped(g_info_win, 0, x, model, width - x - 1,
                      COLOR_PAIR(CP_INFO) | A_BOLD);
    x += draw_clipped(g_info_win, 0, x, "  ·  ", width - x - 1,
                      COLOR_PAIR(CP_INFO) | A_DIM);
    x += draw_clipped(g_info_win, 0, x,
                      short_path_left(g_cwd, width - x - 1),
                      width - x - 1, COLOR_PAIR(CP_INFO));

    if (g_context_count > 0 && x + 8 < width) {
        char ctx[256] = "  ·  ctx: ";
        size_t pos = strlen(ctx);
        for (int i = 0; i < g_context_count && pos + 8 < sizeof(ctx); i++) {
            char name[128];
            base_no_ext(g_contexts[i], name, sizeof(name));
            if (i > 0 && pos + 2 < sizeof(ctx)) {
                ctx[pos++] = ',';
                ctx[pos++] = ' ';
            }
            size_t n = strlen(name);
            if (pos + n >= sizeof(ctx)) n = sizeof(ctx) - pos - 1;
            memcpy(ctx + pos, name, n);
            pos += n;
            ctx[pos] = '\0';
        }
        draw_clipped(g_info_win, 0, x, ctx, width - x - 1,
                     COLOR_PAIR(CP_INFO) | A_DIM);
    }

    if (g_auto_apply && width > 12) {
        const char *tag = "  auto ";
        int tw = render_text_width(tag);
        if (tw + 2 < width)
            draw_clipped(g_info_win, 0, width - tw - 1, tag, tw,
                         COLOR_PAIR(CP_ERROR) | A_BOLD);
    }
    wrefresh(g_info_win);
}

static void draw_status(void) {
    if (!g_status_win) return;
    int width = getmaxx(g_status_win);
    werase(g_status_win);
    wbkgd(g_status_win, COLOR_PAIR(CP_STATUS));

    int x = 1;
    x += draw_clipped(g_status_win, 0, x, g_status, width - 2,
                      COLOR_PAIR(CP_STATUS) | A_BOLD);
    const char *hint = "Enter send · Ctrl+J newline · PgUp/PgDn scroll · /help";
    int hw = render_text_width(hint);
    if (width > hw + x + 4) {
        draw_clipped(g_status_win, 0, width - hw - 1, hint, hw,
                     COLOR_PAIR(CP_STATUS) | A_DIM);
    }
    wrefresh(g_status_win);
}

static void set_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_status, sizeof(g_status), fmt, ap);
    va_end(ap);
    draw_status();
}

static void render_all(void) {
    draw_chat();
    draw_input();
    draw_info();
    draw_status();
}

static void layout_windows(void) {
    int H, W;
    getmaxyx(stdscr, H, W);
    if (H < 6) H = 6;
    if (W < 20) W = 20;

    int desired = input_line_count(W - 4);
    int max_content = (H - 6) / 2;
    if (max_content < 1) max_content = 1;
    if (max_content > 12) max_content = 12;
    int input_content = desired;
    if (input_content < 1) input_content = 1;
    if (input_content > max_content) input_content = max_content;

    int input_h = input_content + 2;
    int chat_h = H - input_h - 2;
    if (chat_h < 3) {
        input_h = H - 5;
        if (input_h < 3) input_h = 3;
        chat_h = H - input_h - 2;
        if (chat_h < 1) chat_h = 1;
    }
    if (chat_h + input_h + 2 > H) {
        chat_h = H - input_h - 2;
        if (chat_h < 1) {
            input_h = H - 3;
            if (input_h < 1) input_h = 1;
            chat_h = 1;
        }
    }

    if (g_term_w == W && g_term_h == H &&
        g_chat_h == chat_h && g_input_h == input_h)
        return;

    int old_width = g_term_w;
    g_term_w = W;
    g_term_h = H;
    g_chat_h = chat_h;
    g_input_h = input_h;

    if (g_chat_win) delwin(g_chat_win);
    if (g_input_win) delwin(g_input_win);
    if (g_info_win) delwin(g_info_win);
    if (g_status_win) delwin(g_status_win);

    g_chat_win = newwin(chat_h, W, 0, 0);
    g_input_win = newwin(input_h, W, chat_h, 0);
    g_info_win = newwin(1, W, chat_h + input_h, 0);
    g_status_win = newwin(1, W, H - 1, 0);

    if (g_chat_win) scrollok(g_chat_win, FALSE);
    if (g_input_win) {
        keypad(g_input_win, TRUE);
        wtimeout(g_input_win, 50);
    }
    if (g_info_win) wbkgd(g_info_win, COLOR_PAIR(CP_INFO));
    if (g_status_win) wbkgd(g_status_win, COLOR_PAIR(CP_STATUS));
    if (old_width != W) g_render_dirty = 1;
    curs_set(1);
}

/* ── input editor ────────────────────────────────────────────────────────── */

static void input_reserve(size_t extra) {
    if (g_input_len + extra + 1 <= g_input_cap) return;
    size_t cap = g_input_cap ? g_input_cap : 256;
    while (cap < g_input_len + extra + 1) cap *= 2;
    char *n = realloc(g_input, cap);
    if (!n) return;
    g_input = n;
    g_input_cap = cap;
}

static void input_insert_bytes(const char *s, size_t n) {
    if (!s || n == 0) return;
    if (g_input_len + n > MAX_INPUT_LEN) return;
    input_reserve(n);
    if (!g_input) return;
    memmove(g_input + g_cursor + n, g_input + g_cursor, g_input_len - g_cursor + 1);
    memcpy(g_input + g_cursor, s, n);
    g_input_len += n;
    g_cursor += n;
}

static void input_set(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n > MAX_INPUT_LEN) n = MAX_INPUT_LEN;
    input_reserve(n);
    if (!g_input) return;
    if (n > 0) memcpy(g_input, s, n);
    g_input[n] = '\0';
    g_input_len = n;
    g_cursor = n;
    g_input_scroll = 0;
}

static void input_clear(void) {
    if (g_input) g_input[0] = '\0';
    g_input_len = 0;
    g_cursor = 0;
    g_input_scroll = 0;
}

static void input_reset(void) {
    input_clear();
    g_history_pos = g_history_count;
    free(g_history_draft);
    g_history_draft = NULL;
}

static void input_backspace(void) {
    if (g_cursor == 0) return;
    size_t prev = g_cursor - 1;
    while (prev > 0 && ((unsigned char)g_input[prev] & 0xC0) == 0x80) prev--;
    size_t n = g_cursor - prev;
    memmove(g_input + prev, g_input + g_cursor, g_input_len - g_cursor + 1);
    g_input_len -= n;
    g_cursor = prev;
}

static void input_delete(void) {
    if (g_cursor >= g_input_len) return;
    size_t n = ui_char_bytes(g_input + g_cursor);
    if (g_cursor + n > g_input_len) n = g_input_len - g_cursor;
    memmove(g_input + g_cursor, g_input + g_cursor + n,
            g_input_len - g_cursor - n + 1);
    g_input_len -= n;
}

static void input_move_left(void) {
    if (g_cursor == 0) return;
    g_cursor--;
    while (g_cursor > 0 && ((unsigned char)g_input[g_cursor] & 0xC0) == 0x80)
        g_cursor--;
}

static void input_move_right(void) {
    if (g_cursor >= g_input_len) return;
    g_cursor += ui_char_bytes(g_input + g_cursor);
    if (g_cursor > g_input_len) g_cursor = g_input_len;
}

static void input_home_line(void) {
    int width = g_term_w - 4;
    if (width < 1) width = 1;
    VisualLine *lines = NULL;
    int count = 0;
    input_visual_lines(g_input, g_input_len, width, &lines, &count);
    int line = 0, col = 0;
    input_cursor_line_col(g_input, g_input_len, g_cursor, width, &line, &col);
    (void)col;
    g_cursor = lines[line].start;
    free(lines);
}

static void input_end_line(void) {
    int width = g_term_w - 4;
    if (width < 1) width = 1;
    VisualLine *lines = NULL;
    int count = 0;
    input_visual_lines(g_input, g_input_len, width, &lines, &count);
    int line = 0, col = 0;
    input_cursor_line_col(g_input, g_input_len, g_cursor, width, &line, &col);
    (void)col;
    g_cursor = lines[line].end;
    free(lines);
}

static void input_kill_to_end(void) {
    g_input[g_cursor] = '\0';
    g_input_len = g_cursor;
}

static void input_kill_line(void) {
    if (g_input_len == 0) return;
    g_input[0] = '\0';
    g_input_len = 0;
    g_cursor = 0;
}

static void input_delete_word(void) {
    if (g_cursor == 0) return;
    size_t end = g_cursor;
    while (end > 0 && isspace((unsigned char)g_input[end - 1])) end--;
    while (end > 0 && !isspace((unsigned char)g_input[end - 1])) end--;
    memmove(g_input + end, g_input + g_cursor, g_input_len - g_cursor + 1);
    g_input_len -= g_cursor - end;
    g_cursor = end;
}

static void history_add(const char *s) {
    if (!s || !*s) return;
    if (g_history_count > 0 &&
        strcmp(g_history[g_history_count - 1], s) == 0) return;
    if (g_history_count >= MAX_HISTORY) {
        free(g_history[0]);
        memmove(g_history, g_history + 1,
                (size_t)(MAX_HISTORY - 1) * sizeof(char *));
        g_history_count--;
    }
    g_history[g_history_count++] = xstrdup(s);
}

static void history_prev(void) {
    if (g_history_count == 0) return;
    if (g_history_pos == g_history_count) {
        free(g_history_draft);
        g_history_draft = xstrdup(g_input);
    }
    if (g_history_pos > 0) g_history_pos--;
    input_set(g_history[g_history_pos]);
}

static void history_next(void) {
    if (g_history_pos >= g_history_count) return;
    g_history_pos++;
    if (g_history_pos == g_history_count) {
        input_set(g_history_draft ? g_history_draft : "");
    } else {
        input_set(g_history[g_history_pos]);
    }
}

static void input_visual_lines(const char *text, size_t len, int width,
                               VisualLine **out, int *out_count) {
    if (width < 1) width = 1;
    VisualLine *lines = NULL;
    int count = 0, cap = 0;

#define VL_ADD(S, E) do { \
        if (count >= cap) { \
            int ncap = cap ? cap * 2 : 16; \
            VisualLine *nv = realloc(lines, (size_t)ncap * sizeof(VisualLine)); \
            if (!nv) break; \
            lines = nv; cap = ncap; \
        } \
        lines[count].start = (S); \
        lines[count].end = (E); \
        count++; \
    } while (0)

    if (len == 0) {
        VL_ADD(0, 0);
    } else {
        size_t start = 0;
        while (start < len) {
            /* A hard newline creates an empty visual line of its own. */
            if (text[start] == '\n') {
                VL_ADD(start, start);
                start++;
                if (start == len) {
                    VL_ADD(len, len);
                    break;
                }
                continue;
            }

            size_t end = start;
            size_t last_space = SIZE_MAX;
            int col = 0;
            while (end < len && text[end] != '\n') {
                size_t cb = ui_char_bytes(text + end);
                int w = ui_char_width(text + end);
                if (col + w > width && end > start) {
                    if (last_space != SIZE_MAX && last_space > start)
                        end = last_space + 1;
                    break;
                }
                if (text[end] == ' ' || text[end] == '\t') last_space = end;
                col += w;
                end += cb;
            }
            if (end == start)
                end = start + ui_char_bytes(text + start);
            VL_ADD(start, end);
            if (end < len && text[end] == '\n') {
                start = end + 1;
                if (start == len) {
                    VL_ADD(len, len);
                    break;
                }
            } else {
                start = end;
            }
        }
    }
#undef VL_ADD

    *out = lines;
    *out_count = count;
}

/* ── popups ──────────────────────────────────────────────────────────────── */

static void popup_restore_input(void) {
    if (g_input_win) {
        keypad(g_input_win, TRUE);
        wtimeout(g_input_win, 50);
    }
    curs_set(1);
}

static void popup_close(WINDOW *pop) {
    if (pop) delwin(pop);
    clearok(curscr, TRUE);
    popup_restore_input();
    render_all();
}

static WINDOW *popup_create(const char *title, int h, int w) {
    if (h > LINES - 2) h = LINES - 2;
    if (w > COLS - 2) w = COLS - 2;
    if (h < 5) h = 5;
    if (w < 30) w = 30;
    int y = (LINES - h) / 2;
    int x = (COLS - w) / 2;
    WINDOW *pop = newwin(h, w, y, x);
    if (!pop) return NULL;
    keypad(pop, TRUE);
    box(pop, 0, 0);
    wattron(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);
    mvwprintw(pop, 0, 2, " %s ", title ? title : "");
    wattroff(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);
    wrefresh(pop);
    return pop;
}

static int popup_text(const char *title, const char *initial, int masked,
                      char *out, size_t outsz) {
    if (!out || outsz == 0) return 0;
    out[0] = '\0';
    int h = 7;
    int w = COLS - 4;
    if (w > 76) w = 76;
    WINDOW *pop = popup_create(title, h, w);
    if (!pop) return 0;

    char buf[1024];
    copy_str(buf, sizeof(buf), initial ? initial : "");
    size_t len = strlen(buf);
    size_t cur = len;

    while (1) {
        werase(pop);
        box(pop, 0, 0);
        wattron(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);
        mvwprintw(pop, 0, 2, " %s ", title ? title : "");
        wattroff(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);
        mvwprintw(pop, 1, 2, "%s", masked ? "Enter value (input hidden):" : "Enter value:");
        mvwprintw(pop, 3, 2, "> ");

        int maxw = w - 6;
        if (maxw < 4) maxw = 4;
        size_t start = (cur > (size_t)maxw) ? cur - (size_t)maxw : 0;
        if (masked) {
            for (size_t i = start; i < len && (int)(i - start) < maxw; i++)
                waddch(pop, '*');
        } else {
            int used = 0;
            size_t bytes = render_fit_bytes(buf + start, maxw, &used);
            waddnstr(pop, buf + start, (int)bytes);
        }
        wmove(pop, 3, 4 + (int)(cur - start));
        wattron(pop, A_DIM);
        mvwprintw(pop, 5, 2, "Enter confirm · Esc cancel");
        wattroff(pop, A_DIM);
        wrefresh(pop);

        int ch = wgetch(pop);
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            copy_str(out, outsz, buf);
            popup_close(pop);
            return 1;
        }
        if (ch == 27) {
            popup_close(pop);
            return 0;
        }
        if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (cur > 0) {
                size_t prev = cur - 1;
                while (prev > 0 && ((unsigned char)buf[prev] & 0xC0) == 0x80)
                    prev--;
                memmove(buf + prev, buf + cur, len - cur + 1);
                len -= cur - prev;
                cur = prev;
            }
        } else if (ch == KEY_DC) {
            if (cur < len) {
                size_t n = ui_char_bytes(buf + cur);
                memmove(buf + cur, buf + cur + n, len - cur - n + 1);
                len -= n;
            }
        } else if (ch == KEY_LEFT) {
            if (cur > 0) {
                cur--;
                while (cur > 0 && ((unsigned char)buf[cur] & 0xC0) == 0x80)
                    cur--;
            }
        } else if (ch == KEY_RIGHT) {
            if (cur < len) cur += ui_char_bytes(buf + cur);
            if (cur > len) cur = len;
        } else if (ch == KEY_HOME) {
            cur = 0;
        } else if (ch == KEY_END) {
            cur = len;
        } else if (ch == 21) { /* Ctrl+U */
            buf[0] = '\0';
            len = cur = 0;
        } else if (ch >= 32 && ch < 127 && len < sizeof(buf) - 1) {
            memmove(buf + cur + 1, buf + cur, len - cur + 1);
            buf[cur++] = (char)ch;
            len++;
        } else if (ch >= 128 && len < sizeof(buf) - 1) {
            memmove(buf + cur + 1, buf + cur, len - cur + 1);
            buf[cur++] = (char)ch;
            len++;
        }
    }
}

static int popup_menu(const char *title, const char *hint, const char **items,
                      int count, int selected) {
    if (count <= 0) return -1;
    int visible = count;
    int max_visible = LINES - 8;
    if (max_visible < 1) max_visible = 1;
    if (visible > max_visible) visible = max_visible;
    int h = visible + 4;
    int w = COLS - 4;
    if (w > 88) w = 88;
    WINDOW *pop = popup_create(title, h, w);
    if (!pop) return -1;

    if (selected < 0) selected = 0;
    if (selected >= count) selected = count - 1;
    int top = 0;

    while (1) {
        if (selected < top) top = selected;
        if (selected >= top + visible) top = selected - visible + 1;
        if (top < 0) top = 0;

        werase(pop);
        box(pop, 0, 0);
        wattron(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);
        mvwprintw(pop, 0, 2, " %s ", title ? title : "");
        wattroff(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);

        for (int i = 0; i < visible; i++) {
            int idx = top + i;
            if (idx >= count) break;
            int y = 2 + i;
            if (idx == selected) wattron(pop, A_REVERSE);
            int used = 0;
            size_t bytes = render_fit_bytes(items[idx], w - 4, &used);
            mvwaddnstr(pop, y, 2, items[idx], (int)bytes);
            if (idx == selected) wattroff(pop, A_REVERSE);
        }

        if (hint && *hint) {
            wattron(pop, A_DIM);
            int used = 0;
            size_t bytes = render_fit_bytes(hint, w - 4, &used);
            mvwaddnstr(pop, h - 2, 2, hint, (int)bytes);
            wattroff(pop, A_DIM);
        }
        if (count > visible) {
            char pos[32];
            snprintf(pos, sizeof(pos), "%d/%d", selected + 1, count);
            wattron(pop, A_DIM);
            mvwprintw(pop, h - 2, w - (int)strlen(pos) - 2, "%s", pos);
            wattroff(pop, A_DIM);
        }
        wrefresh(pop);

        int ch = wgetch(pop);
        if (ch == KEY_UP) selected--;
        else if (ch == KEY_DOWN) selected++;
        else if (ch == KEY_PPAGE) selected -= visible;
        else if (ch == KEY_NPAGE) selected += visible;
        else if (ch == KEY_HOME) selected = 0;
        else if (ch == KEY_END) selected = count - 1;
        else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            popup_close(pop);
            return selected;
        } else if (ch == 27) {
            popup_close(pop);
            return -1;
        }
        if (selected < 0) selected = 0;
        if (selected >= count) selected = count - 1;
    }
}

static int confirm_popup(const char *title, const char *body, const char *prompt) {
    int w = COLS - 4;
    if (w > 90) w = 90;
    if (w < 30) w = 30;
    RenderBuffer lines;
    render_buffer_init(&lines);
    render_text(body ? body : "", w - 4, STYLE_NORMAL, "", "", STYLE_NORMAL, &lines);

    int visible = LINES - 9;
    if (visible < 3) visible = 3;
    if (visible > 14) visible = 14;
    int h = visible + 5;
    WINDOW *pop = popup_create(title, h, w);
    if (!pop) {
        render_buffer_free(&lines);
        return 0;
    }

    int top = 0;
    while (1) {
        if (top > lines.count - visible) top = lines.count - visible;
        if (top < 0) top = 0;
        werase(pop);
        box(pop, 0, 0);
        wattron(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);
        mvwprintw(pop, 0, 2, " %s ", title ? title : "");
        wattroff(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);

        for (int i = 0; i < visible && top + i < lines.count; i++)
            draw_render_line(pop, 2 + i, &lines.lines[top + i], w - 2);

        if (prompt && *prompt) {
            wattron(pop, COLOR_PAIR(CP_USER) | A_BOLD);
            int used = 0;
            size_t bytes = render_fit_bytes(prompt, w - 4, &used);
            mvwaddnstr(pop, h - 2, 2, prompt, (int)bytes);
            wattroff(pop, COLOR_PAIR(CP_USER) | A_BOLD);
        }
        if (lines.count > visible) {
            char pos[32];
            snprintf(pos, sizeof(pos), "%d/%d", top + 1, lines.count);
            wattron(pop, A_DIM);
            mvwprintw(pop, h - 2, w - (int)strlen(pos) - 2, "%s", pos);
            wattroff(pop, A_DIM);
        }
        wrefresh(pop);

        int ch = wgetch(pop);
        if (ch == 'y' || ch == 'Y') {
            popup_close(pop);
            render_buffer_free(&lines);
            return 1;
        }
        if (ch == 'n' || ch == 'N' || ch == 27) {
            popup_close(pop);
            render_buffer_free(&lines);
            return 0;
        }
        if (ch == KEY_UP) top--;
        else if (ch == KEY_DOWN) top++;
        else if (ch == KEY_PPAGE) top -= visible;
        else if (ch == KEY_NPAGE) top += visible;
    }
}

/* ── string builder for tool results ─────────────────────────────────────── */

static void str_appendf(char **buf, size_t *len, const char *fmt, ...) {
    if (!buf || !len) return;
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    char *nb = realloc(*buf, *len + (size_t)n + 1);
    if (!nb) { va_end(ap2); return; }
    vsnprintf(nb + *len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    *buf = nb;
    *len += (size_t)n;
}

/* ── contexts ────────────────────────────────────────────────────────────── */

static int context_resolve(const char *name, char *out, size_t outsz) {
    if (!name || !*name) return 0;
    char tmp[PATH_MAX];
    if (name[0] == '~' || name[0] == '/' || strchr(name, '/')) {
        expand_path(name, tmp, sizeof(tmp));
        normalize_path(tmp, out, outsz);
        return 1;
    }
    char clean[128];
    copy_str(clean, sizeof(clean), name);
    for (char *p = clean; *p; p++) {
        if (*p == ' ' || *p == '/') *p = '_';
        if (*p == '.' && p[1] == '.') *p = '_';
    }
    if (strstr(clean, ".md") == NULL)
        snprintf(out, outsz, "%s/%s.md", config_context_dir(), clean);
    else
        snprintf(out, outsz, "%s/%s", config_context_dir(), clean);
    return 1;
}

static int context_is_active(const char *path) {
    for (int i = 0; i < g_context_count; i++)
        if (strcmp(g_contexts[i], path) == 0) return 1;
    return 0;
}

static void context_add_path(const char *path) {
    char norm[PATH_MAX];
    normalize_path(path, norm, sizeof(norm));
    if (context_is_active(norm)) return;
    if (g_context_count >= MAX_CONTEXTS) {
        add_system("Too many active contexts (max %d).", MAX_CONTEXTS);
        return;
    }
    copy_str(g_contexts[g_context_count++], PATH_MAX, norm);
    save_contexts();
}

static void save_contexts(void) {
    const char *vals[MAX_CONTEXTS];
    for (int i = 0; i < g_context_count; i++) vals[i] = g_contexts[i];
    config_set_string_array("contexts", vals, g_context_count);
}

static int load_saved_contexts(void) {
    char **list = NULL;
    int n = config_get_string_array("contexts", &list);
    g_context_count = 0;
    for (int i = 0; i < n; i++) {
        if (g_context_count >= MAX_CONTEXTS) {
            free(list[i]);
            continue;
        }
        char path[PATH_MAX];
        expand_path(list[i], path, sizeof(path));
        normalize_path(path, g_contexts[g_context_count], PATH_MAX);
        if (access(g_contexts[g_context_count], R_OK) == 0)
            g_context_count++;
        free(list[i]);
    }
    free(list);
    return g_context_count;
}

static void context_use(const char *name) {
    char path[PATH_MAX];
    if (!context_resolve(name, path, sizeof(path))) {
        add_system("Usage: /context use <name|path>");
        return;
    }
    if (access(path, R_OK) != 0) {
        add_system("Context not found: %s", path);
        return;
    }
    context_add_path(path);
    set_status("Context active: %s", base_name(path));
}

static void context_off(const char *name) {
    if (!name || !*name) {
        g_context_count = 0;
        save_contexts();
        set_status("All contexts deactivated.");
        return;
    }
    char path[PATH_MAX];
    context_resolve(name, path, sizeof(path));
    char norm[PATH_MAX];
    normalize_path(path, norm, sizeof(norm));
    int removed = 0;
    for (int i = 0; i < g_context_count; i++) {
        if (strcmp(g_contexts[i], norm) == 0 ||
            strcmp(base_name(g_contexts[i]), base_name(norm)) == 0) {
            for (int j = i; j < g_context_count - 1; j++)
                copy_str(g_contexts[j], PATH_MAX, g_contexts[j + 1]);
            g_context_count--;
            removed = 1;
            break;
        }
    }
    if (removed) {
        save_contexts();
        set_status("Context deactivated: %s", base_name(norm));
    } else {
        add_system("Context is not active: %s", name);
    }
}

static int cmp_str_ptr(const void *a, const void *b) {
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

static void context_list(void) {
    DIR *d = opendir(config_context_dir());
    char **names = NULL;
    int count = 0, cap = 0;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            size_t n = strlen(e->d_name);
            if (n < 4 || strcmp(e->d_name + n - 3, ".md") != 0) continue;
            if (count >= cap) {
                int nc = cap ? cap * 2 : 16;
                char **nn = realloc(names, (size_t)nc * sizeof(char *));
                if (!nn) break;
                names = nn;
                cap = nc;
            }
            names[count++] = xstrdup(e->d_name);
        }
        closedir(d);
    }
    if (count > 1)
        qsort(names, (size_t)count, sizeof(char *), cmp_str_ptr);

    size_t blen = 0;
    char *body = NULL;
    str_appendf(&body, &blen, "**Contexts** in `%s`\n\n", config_context_dir());
    if (count == 0) {
        str_appendf(&body, &blen, "_No context files yet._\n\n");
    } else {
        for (int i = 0; i < count; i++) {
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/%s", config_context_dir(), names[i]);
            char name[128];
            base_no_ext(names[i], name, sizeof(name));
            str_appendf(&body, &blen, "- %s `%s`\n",
                        context_is_active(path) ? "**active**" : "inactive", name);
        }
        str_appendf(&body, &blen, "\n");
    }
    for (int i = 0; i < g_context_count; i++) {
        char name[128];
        base_no_ext(g_contexts[i], name, sizeof(name));
        int in_dir = strncmp(g_contexts[i], config_context_dir(),
                             strlen(config_context_dir())) == 0;
        if (!in_dir)
            str_appendf(&body, &blen, "- **active** `%s` (%s)\n",
                        name, g_contexts[i]);
    }
    str_appendf(&body, &blen,
                "\nUse `/context new <name>`, `/context use <name>`, "
                "`/context edit <name>`, `/context off [name]`.\n");
    chat_add(MSG_RAW, "Contexts", body ? body : "");
    free(body);
    for (int i = 0; i < count; i++) free(names[i]);
    free(names);
    set_status("Contexts listed.");
}

static void context_new(const char *name) {
    char clean[128];
    if (!name || !*name) {
        if (!popup_text("New context", "", 0, clean, sizeof(clean)) ||
            !clean[0]) {
            set_status("Cancelled.");
            return;
        }
    } else {
        copy_str(clean, sizeof(clean), name);
    }
    char path[PATH_MAX];
    context_resolve(clean, path, sizeof(path));
    if (access(path, F_OK) != 0) {
        mkdir_p(config_context_dir());
        FILE *f = fopen(path, "w");
        if (!f) {
            add_system("Could not create context: %s", path);
            return;
        }
        fprintf(f,
                "# SnowFox Context: %s\n\n"
                "## Role\n"
                "Describe the role and behaviour the AI should adopt.\n\n"
                "## Project\n"
                "Describe the project, architecture, conventions and important files.\n\n"
                "## Rules\n"
                "- Follow the project's coding style.\n"
                "- Explain changes before applying them.\n\n"
                "## Notes\n"
                "- Add reusable instructions, commands or domain knowledge here.\n",
                base_name(path));
        fclose(f);
    }
    open_editor(path);
    context_add_path(path);
    add_system("Context created and activated: %s", path);
}

static void context_edit(const char *name) {
    char path[PATH_MAX];
    if (!name || !*name) {
        if (g_context_count > 0) {
            copy_str(path, sizeof(path), g_contexts[0]);
        } else {
            add_system("Usage: /context edit <name>");
            return;
        }
    } else {
        context_resolve(name, path, sizeof(path));
    }
    if (access(path, F_OK) != 0) {
        add_system("Context file does not exist: %s", path);
        return;
    }
    open_editor(path);
    add_system("Edited context: %s", path);
}

static void context_remove(const char *name) {
    char path[PATH_MAX];
    if (!name || !*name || !context_resolve(name, path, sizeof(path))) {
        add_system("Usage: /context rm <name>");
        return;
    }
    if (access(path, F_OK) != 0) {
        add_system("Context file does not exist: %s", path);
        return;
    }
    char body[PATH_MAX + 128];
    snprintf(body, sizeof(body), "%s\n\nThis cannot be undone.", path);
    if (!confirm_popup("Delete context?", body, "Delete file? [y/N]")) {
        set_status("Cancelled.");
        return;
    }
    if (remove(path) == 0) {
        context_off(path);
        add_system("Deleted context: %s", path);
    } else {
        add_system("Could not delete context: %s", path);
    }
}

static void context_show(const char *name) {
    if (!name || !*name) {
        if (g_context_count == 0) {
            add_system("No active contexts.");
            return;
        }
        for (int i = 0; i < g_context_count; i++) {
            size_t len = 0;
            char *content = read_file_dup(g_contexts[i], &len);
            char title[160];
            base_no_ext(g_contexts[i], title, sizeof(title));
            chat_add(MSG_RAW, title, content ? content : "*(could not read file)*");
            free(content);
        }
        return;
    }
    char path[PATH_MAX];
    context_resolve(name, path, sizeof(path));
    size_t len = 0;
    char *content = read_file_dup(path, &len);
    if (!content) {
        add_system("Could not read context: %s", path);
        return;
    }
    char title[160];
    base_no_ext(path, title, sizeof(title));
    chat_add(MSG_RAW, title, content);
    free(content);
}

static void open_editor(const char *path) {
    const char *ed = getenv("VISUAL");
    if (!ed || !*ed) ed = getenv("EDITOR");
    if (!ed || !*ed) ed = "nano";

    char qpath[PATH_MAX * 2];
    shell_quote(path, qpath, sizeof(qpath));
    char cmd[PATH_MAX * 2 + 256];
    snprintf(cmd, sizeof(cmd), "%s %s", ed, qpath);

    def_prog_mode();
    endwin();
    int rc = system(cmd);
    reset_prog_mode();
    refresh();
    clearok(curscr, TRUE);
    popup_restore_input();
    mark_dirty();
    render_all();
    set_status(rc == 0 ? "Editor closed." : "Editor exited with status %d.", rc);
}

/* ── provider / API / model management ───────────────────────────────────── */

static void key_hint(const char *key, char *out, size_t outsz) {
    size_t n = key ? strlen(key) : 0;
    if (n == 0) copy_str(out, outsz, "no key");
    else if (n <= 4) copy_str(out, outsz, "set");
    else snprintf(out, outsz, "****%s", key + n - 4);
}

static void api_prompt(void) {
    ProviderConfig *p = config_provider_active();
    if (!p) {
        add_system("No provider selected.");
        return;
    }
    char title[128];
    snprintf(title, sizeof(title), "API key for %s", p->id);
    char key[CFG_KEY_MAX];
    if (!popup_text(title, "", 1, key, sizeof(key))) {
        set_status("Cancelled.");
        return;
    }
    copy_str(p->api_key, sizeof(p->api_key), key);
    p->key_from_env = 0;
    config_save();
    set_status("API key saved for %s.", p->id);
}

static void baseurl_prompt(void) {
    ProviderConfig *p = config_provider_active();
    if (!p) {
        add_system("No provider selected.");
        return;
    }
    char url[CFG_URL_MAX];
    char title[128];
    snprintf(title, sizeof(title), "Base URL for %s", p->id);
    if (!popup_text(title, p->base_url, 0, url, sizeof(url))) {
        set_status("Cancelled.");
        return;
    }
    copy_str(p->base_url, sizeof(p->base_url), url);
    config_save();
    set_status("Base URL saved.");
}

static void model_set(const char *name) {
    ProviderConfig *p = config_provider_active();
    if (!p) {
        add_system("No provider selected.");
        return;
    }
    if (!name || !*name) {
        model_prompt(NULL);
        return;
    }
    copy_str(p->model, sizeof(p->model), name);
    config_save();
    set_status("Model set: %s", p->model);
}

static void model_prompt(const char *filter) {
    ProviderConfig *p = config_provider_active();
    if (!p) {
        add_system("No provider selected.");
        return;
    }
    set_status("Fetching models for %s ...", p->id);
    draw_status();
    char models[128][CFG_MODEL_MAX];
    char err[512] = "";
    int n = ai_list_models(p, models, 128, err, sizeof(err));
    if (n <= 0) {
        add_system("Could not load models: %s", err[0] ? err : "unknown error");
        set_status("Model list failed.");
        return;
    }

    const char *items[128];
    int shown = 0;
    for (int i = 0; i < n; i++) {
        if (filter && *filter &&
            strcasestr(models[i], filter) == NULL) continue;
        items[shown++] = models[i];
    }
    if (shown == 0) {
        add_system("No model matches '%s'.", filter);
        set_status("No matching model.");
        return;
    }
    int sel = 0;
    for (int i = 0; i < shown; i++) {
        if (strcmp(items[i], p->model) == 0) { sel = i; break; }
    }
    int choice = popup_menu("Select model", "Enter select · Esc cancel",
                            items, shown, sel);
    if (choice < 0) {
        set_status("Cancelled.");
        return;
    }
    copy_str(p->model, sizeof(p->model), items[choice]);
    config_save();
    set_status("Model set: %s", p->model);
    if (err[0]) add_system("%s", err);
}

static void provider_add_flow(void) {
    char id[CFG_ID_MAX];
    if (!popup_text("New provider ID", "", 0, id, sizeof(id)) || !id[0]) {
        set_status("Cancelled.");
        return;
    }
    for (char *p = id; *p; p++) *p = (char)tolower((unsigned char)*p);

    const char *kinds[] = {
        "gemini (Google)",
        "openai (OpenAI-compatible, Ollama, OpenRouter, Groq ...)",
        "anthropic (Claude)"
    };
    int k = popup_menu("Provider type", "Enter select · Esc cancel", kinds, 3, 1);
    if (k < 0) { set_status("Cancelled."); return; }
    ProviderKind kind = k == 0 ? PROVIDER_GEMINI
                              : (k == 2 ? PROVIDER_ANTHROPIC : PROVIDER_OPENAI);

    char base[CFG_URL_MAX];
    if (!popup_text("Base URL", provider_default_base(kind), 0, base, sizeof(base)))
        return;
    if (!config_add_provider(id, kind, base)) {
        add_system("Invalid provider id: %s", id);
        return;
    }

    char key[CFG_KEY_MAX];
    if (popup_text("API key (optional)", "", 1, key, sizeof(key)) && key[0]) {
        ProviderConfig *p = config_provider_find(id);
        if (p) {
            copy_str(p->api_key, sizeof(p->api_key), key);
            p->key_from_env = 0;
        }
    }

    char model[CFG_MODEL_MAX];
    if (popup_text("Default model", provider_default_model(kind), 0,
                   model, sizeof(model)) && model[0]) {
        ProviderConfig *p = config_provider_find(id);
        if (p) copy_str(p->model, sizeof(p->model), model);
    }
    config_set_active_provider(id);
    add_system("Provider added and activated: %s", id);
    set_status("Provider: %s", id);
}

static void provider_menu(void) {
    while (1) {
        int n = config_provider_count();
        if (n <= 0) return;
        char bufs[64][256];
        const char *items[64];
        ProviderConfig *active = config_provider_active();
        int sel = 0;
        for (int i = 0; i < n && i < 64; i++) {
            ProviderConfig *p = config_provider_at(i);
            char key[64];
            key_hint(p->api_key, key, sizeof(key));
            snprintf(bufs[i], sizeof(bufs[i]), "%s %-12s  %-22s  %s",
                     (active && strcmp(active->id, p->id) == 0) ? "*" : " ",
                     p->id, p->model, key);
            items[i] = bufs[i];
            if (active && strcmp(active->id, p->id) == 0) sel = i;
        }

        int visible = n < 12 ? n : 12;
        int h = visible + 4;
        int w = COLS - 4;
        if (w > 96) w = 96;
        WINDOW *pop = popup_create("Providers", h, w);
        if (!pop) return;
        int top = 0;
        int done = 0;
        while (!done) {
            if (sel < top) top = sel;
            if (sel >= top + visible) top = sel - visible + 1;
            werase(pop);
            box(pop, 0, 0);
            wattron(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);
            mvwprintw(pop, 0, 2, " Providers ");
            wattroff(pop, COLOR_PAIR(CP_BORDER) | A_BOLD);
            for (int i = 0; i < visible; i++) {
                int idx = top + i;
                if (idx >= n) break;
                if (idx == sel) wattron(pop, A_REVERSE);
                int used = 0;
                size_t bytes = render_fit_bytes(items[idx], w - 4, &used);
                mvwaddnstr(pop, 2 + i, 2, items[idx], (int)bytes);
                if (idx == sel) wattroff(pop, A_REVERSE);
            }
            wattron(pop, A_DIM);
            mvwprintw(pop, h - 2, 2,
                      "Enter select · n new · k key · m model · b URL · d delete · Esc");
            wattroff(pop, A_DIM);
            wrefresh(pop);

            int ch = wgetch(pop);
            if (ch == KEY_UP) sel--;
            else if (ch == KEY_DOWN) sel++;
            else if (ch == KEY_PPAGE) sel -= visible;
            else if (ch == KEY_NPAGE) sel += visible;
            else if (ch == 27) { done = 1; }
            else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
                ProviderConfig *p = config_provider_at(sel);
                if (p) {
                    config_set_active_provider(p->id);
                    set_status("Provider: %s", p->id);
                }
                done = 1;
            } else if (ch == 'n') {
                provider_add_flow();
                done = 1;
            } else if (ch == 'k') {
                ProviderConfig *p = config_provider_at(sel);
                if (p) {
                    config_set_active_provider(p->id);
                    popup_close(pop);
                    api_prompt();
                    return;
                }
            } else if (ch == 'm') {
                ProviderConfig *p = config_provider_at(sel);
                if (p) {
                    config_set_active_provider(p->id);
                    popup_close(pop);
                    model_prompt(NULL);
                    return;
                }
            } else if (ch == 'b') {
                ProviderConfig *p = config_provider_at(sel);
                if (p) {
                    config_set_active_provider(p->id);
                    popup_close(pop);
                    baseurl_prompt();
                    return;
                }
            } else if (ch == 'd') {
                ProviderConfig *p = config_provider_at(sel);
                if (p && n > 1) {
                    char body[256];
                    snprintf(body, sizeof(body), "Remove provider '%s'?", p->id);
                    popup_close(pop);
                    if (confirm_popup("Delete provider?", body, "Delete? [y/N]")) {
                        config_remove_provider(p->id);
                        set_status("Provider removed.");
                    }
                    return;
                }
            }
            if (sel < 0) sel = 0;
            if (sel >= n) sel = n - 1;
        }
        popup_close(pop);
        return;
    }
}

/* ── shell / file tools ──────────────────────────────────────────────────── */

static int execute_shell(const char *cmd, char **output, int *exit_code) {
    if (output) *output = NULL;
    if (exit_code) *exit_code = -1;
    if (!cmd || !*cmd) return -1;

    if (!safety_check(cmd)) {
        if (output) *output = xstrdup("[Safety] Command blocked by SnowFox.");
        return -2;
    }

    char qcwd[PATH_MAX * 2];
    char qcmd[TOOL_OUTPUT_LIMIT * 2 + 1024];
    shell_quote(g_cwd, qcwd, sizeof(qcwd));
    shell_quote(cmd, qcmd, sizeof(qcmd));

    char full[sizeof(qcwd) + sizeof(qcmd) + 128];
    if (g_has_timeout)
        snprintf(full, sizeof(full),
                 "cd %s && timeout 120s sh -c %s 2>&1 </dev/null",
                 qcwd, qcmd);
    else
        snprintf(full, sizeof(full),
                 "cd %s && sh -c %s 2>&1 </dev/null", qcwd, qcmd);

    FILE *fp = popen(full, "r");
    if (!fp) return -1;

    char *buf = NULL;
    size_t len = 0, cap = 0;
    char chunk[4096];
    int truncated = 0;
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        if (len + n <= TOOL_OUTPUT_LIMIT) {
            if (len + n + 1 > cap) {
                size_t nc = cap ? cap * 2 : 8192;
                while (nc < len + n + 1) nc *= 2;
                char *nb = realloc(buf, nc);
                if (!nb) break;
                buf = nb;
                cap = nc;
            }
            memcpy(buf + len, chunk, n);
            len += n;
        } else {
            truncated = 1;
        }
    }
    int status = pclose(fp);
    if (exit_code) {
        if (WIFEXITED(status)) *exit_code = WEXITSTATUS(status);
        else *exit_code = -1;
    }
    if (!buf) buf = xstrdup("");
    buf[len] = '\0';

    char *clean = render_sanitize_dup(buf);
    free(buf);
    if (!clean) clean = xstrdup("");
    if (truncated) {
        size_t clen = strlen(clean);
        char *nb = realloc(clean, clen + 64);
        if (nb) {
            clean = nb;
            strcat(clean, "\n[output truncated]\n");
        }
    }
    if (output) *output = clean;
    else free(clean);
    return 0;
}

static int write_file_safe(const char *path, const char *content,
                           char *err, size_t errsz) {
    if (err && errsz) err[0] = '\0';
    if (!path || !*path) {
        if (err) snprintf(err, errsz, "Empty file path.");
        return -1;
    }
    char expanded[PATH_MAX * 2];
    char norm[PATH_MAX * 2];
    expand_path(path, expanded, sizeof(expanded));
    normalize_path(expanded, norm, sizeof(norm));

    if (path_is_system(norm)) {
        if (err) snprintf(err, errsz, "Refusing to write to system path: %.400s", norm);
        return -1;
    }

    char parent[PATH_MAX * 2];
    copy_str(parent, sizeof(parent), norm);
    char *slash = strrchr(parent, '/');
    if (slash) {
        *slash = '\0';
        if (parent[0]) mkdir_p(parent);
    }

    struct stat st;
    if (stat(norm, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (err) snprintf(err, errsz, "%.400s is a directory.", norm);
        return -1;
    }

    FILE *f = fopen(norm, "wb");
    if (!f) {
        if (err) snprintf(err, errsz, "Could not open %.300s: %.120s", norm,
                          strerror(errno));
        return -1;
    }
    size_t n = content ? strlen(content) : 0;
    if (n > 0 && fwrite(content, 1, n, f) != n) {
        if (err) snprintf(err, errsz, "Could not write %.400s.", norm);
        fclose(f);
        return -1;
    }
    fclose(f);
    return 0;
}

static void execute_tool_actions(const char *response, int *did_something,
                                 char **tool_result) {
    if (did_something) *did_something = 0;
    if (tool_result) *tool_result = NULL;
    ParsedActions actions;
    parse_ai_actions(response ? response : "", &actions);
    size_t rlen = 0;
    char *result = NULL;

    if (actions.file_count > 0) {
        size_t blen = 0;
        char *body = NULL;
        int all_inside = 1;
        for (int i = 0; i < actions.file_count; i++) {
            char expanded[PATH_MAX * 2];
            char norm[PATH_MAX * 2];
            expand_path(actions.files[i].path, expanded, sizeof(expanded));
            normalize_path(expanded, norm, sizeof(norm));
            struct stat st;
            int outside = !path_within_dir(norm, g_cwd);
            if (outside) all_inside = 0;
            str_appendf(&body, &blen, "%s%s%s\n", norm,
                        stat(norm, &st) == 0 ? "  (overwrite)" : "",
                        outside ? "  (outside workspace)" : "");
        }
        int do_write = g_auto_apply && all_inside;
        if (!do_write) {
            char title[64];
            snprintf(title, sizeof(title), "AI wants to write %d file(s)",
                     actions.file_count);
            do_write = confirm_popup(title, body, "Write files? [y/N]");
        }
        if (do_write) {
            for (int i = 0; i < actions.file_count; i++) {
                char err[512] = "";
                int rc = write_file_safe(actions.files[i].path,
                                         actions.files[i].content, err,
                                         sizeof(err));
                char expanded[PATH_MAX * 2];
                char norm[PATH_MAX * 2];
                expand_path(actions.files[i].path, expanded, sizeof(expanded));
                normalize_path(expanded, norm, sizeof(norm));
                if (rc == 0) {
                    chat_addf(MSG_TOOL, "write", "Wrote `%s` (%zu bytes)",
                              norm, strlen(actions.files[i].content));
                    str_appendf(&result, &rlen, "Wrote %s (%zu bytes)\n",
                                norm, strlen(actions.files[i].content));
                    if (did_something) *did_something = 1;
                } else {
                    chat_addf(MSG_TOOL, "write", "Failed `%s`: %s",
                              norm, err);
                    str_appendf(&result, &rlen, "Failed %s: %s\n", norm, err);
                    if (did_something) *did_something = 1;
                }
            }
        } else {
            str_appendf(&result, &rlen, "User declined file writes.\n");
            if (did_something) *did_something = 1;
        }
        free(body);
    }

    for (int i = 0; i < actions.command_count; i++) {
        char body[4096];
        snprintf(body, sizeof(body), "cwd: %.1000s\n\n%.3000s", g_cwd,
                 actions.commands[i]);
        if (!confirm_popup("AI wants to run a command", body,
                           "Run this command? [y/N]")) {
            str_appendf(&result, &rlen, "User declined command: %s\n",
                        actions.commands[i]);
            if (did_something) *did_something = 1;
            continue;
        }
        char *out = NULL;
        int code = -1;
        int rc = execute_shell(actions.commands[i], &out, &code);
        if (rc == 0) {
            chat_addf(MSG_TOOL, "shell", "$ %s\n%s\n[exit %d]",
                      actions.commands[i], out ? out : "", code);
            str_appendf(&result, &rlen,
                        "Command: %s\nExit: %d\nOutput:\n%s\n",
                        actions.commands[i], code, out ? out : "");
            if (did_something) *did_something = 1;
        } else {
            chat_addf(MSG_TOOL, "shell", "$ %s\n%s",
                      actions.commands[i], out ? out : "execution failed");
            str_appendf(&result, &rlen, "Command failed: %s\n%s\n",
                        actions.commands[i], out ? out : "");
            if (did_something) *did_something = 1;
        }
        free(out);
    }

    parsed_actions_free(&actions);
    if (tool_result) *tool_result = result;
    else free(result);
}

static void add_system(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    char *buf = malloc((size_t)n + 1);
    if (!buf) { va_end(ap2); return; }
    vsnprintf(buf, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    chat_add(MSG_SYSTEM, "System", buf);
    free(buf);
    mark_dirty();
}

/* ── system prompt / AI loop ─────────────────────────────────────────────── */

static char *build_system_prompt(void) {
    size_t len = 0;
    char *s = NULL;

    str_appendf(&s, &len,
        "You are SnowFox AI, an agentic terminal assistant.\n"
        "Working directory: `%s`\n"
        "Context directory: `%s`\n\n"
        "## Markdown\n"
        "Your answers are rendered as Markdown in a terminal. Use headings, "
        "**bold**, `inline code`, lists and fenced code blocks with a language "
        "tag. Keep prose readable and avoid overly long lines.\n\n"
        "## Creating files\n"
        "To create or overwrite a file, output a fenced code block with the "
        "target path in the info string, for example:\n\n"
        "```c filename=src/example.c\n"
        "/* complete file content */\n"
        "```\n\n"
        "Rules for file blocks:\n"
        "- Emit the COMPLETE file content, not a diff or an excerpt, unless the "
        "user explicitly asks for a snippet.\n"
        "- Use paths relative to the working directory. Do not use '..' to "
        "escape it.\n"
        "- You may create any file type: C sources and headers, Makefiles, "
        "Markdown, JSON, shell scripts, HTML, configuration files, etc.\n"
        "- Never claim that a file was written unless you emitted a file block.\n\n"
        "## Running commands\n"
        "To run a shell command, output a fenced block tagged `run`:\n\n"
        "```run\n"
        "ls -la\n"
        "```\n\n"
        "The command is executed in the working directory after the user "
        "confirms it. Never use a run block for examples or explanations. "
        "After tool results arrive, continue the task; if no more tools are "
        "needed, give the final answer.\n\n"
        "## Contexts\n"
        "Reusable Markdown context files live in the context directory. The "
        "currently active contexts are appended below.\n",
        g_cwd, config_context_dir());

    size_t total = 0;
    for (int i = 0; i < g_context_count; i++) {
        size_t clen = 0;
        char *content = read_file_dup(g_contexts[i], &clen);
        if (!content) continue;
        if (total + clen > CONTEXT_MAX_BYTES) {
            free(content);
            break;
        }
        char name[128];
        base_no_ext(g_contexts[i], name, sizeof(name));
        str_appendf(&s, &len, "\n## Active context: %s\n\n%s\n", name, content);
        total += clen;
        free(content);
    }

    return s ? s : xstrdup("");
}

static void stream_cb(const char *text, void *userdata) {
    (void)userdata;
    if (!text || !*text) return;
    chat_append_last(text);
    long long now = now_ms();
    if (now - g_last_stream_draw >= STREAM_REDRAW_MS) {
        g_last_stream_draw = now;
        if (g_stream_msg >= 0 && g_stream_msg < g_log.count) {
            size_t n = strlen(g_log.items[g_stream_msg].text);
            set_status("Streaming ... %zu characters", n);
        }
        draw_chat();
    }
}

static void agent_round(const char *prompt, int first);

static void send_to_ai(const char *prompt) {
    ProviderConfig *p = config_provider_active();
    if (!p) {
        add_system("No provider configured. Use /provider to add one.");
        return;
    }
    if (!p->model[0]) {
        add_system("No model selected. Use /models.");
        return;
    }
    g_tool_round = 0;
    agent_round(prompt, 1);
}

static void agent_round(const char *prompt, int first) {
    (void)first;
    ProviderConfig *p = config_provider_active();
    if (!p) return;

    chat_add(MSG_ASSISTANT, "AI", "");
    g_stream_msg = g_log.count - 1;
    g_last_stream_draw = 0;
    set_status("Waiting for %s ...", p->id);
    draw_chat();

    char *system_prompt = build_system_prompt();
    char *err = NULL;
    int rc = ai_stream_chat(p, system_prompt, &g_ctx, prompt,
                            stream_cb, NULL, &err);
    free(system_prompt);

    mark_dirty();
    draw_chat();

    if (rc != 0) {
        add_system("AI error: %s", err ? err : "unknown error");
        free(err);
        set_status("Request failed.");
        g_stream_msg = -1;
        return;
    }

    char *response = xstrdup(g_log.items[g_stream_msg].text);
    int did_something = 0;
    char *tool_result = NULL;
    execute_tool_actions(response, &did_something, &tool_result);
    free(response);

    if (did_something && g_tool_round < MAX_TOOL_ROUNDS) {
        g_tool_round++;
        size_t len = 0;
        char *follow = NULL;
        str_appendf(&follow, &len,
                    "Tool results from the actions you requested:\n\n%s\n\n"
                    "Continue the task. If you need more files or commands, "
                    "emit the appropriate blocks; otherwise give the final "
                    "answer to the user.",
                    tool_result ? tool_result : "(no output)");
        free(tool_result);
        agent_round(follow, 0);
        free(follow);
    } else {
        if (did_something)
            add_system("Maximum tool rounds reached. Please review the result.");
        free(tool_result);
        set_status("Ready");
        g_stream_msg = -1;
    }
}

/* ── built-in commands ───────────────────────────────────────────────────── */

static const char *HELP_TEXT =
    "# SnowFox AI - Commands\n\n"
    "## Chat\n"
    "- `/help` - show this help\n"
    "- `/clear`, `/reset` - clear the chat and the AI conversation\n"
    "- `/exit`, `/quit` - quit SnowFox AI\n"
    "- `Enter` sends, `Ctrl+J` inserts a newline\n"
    "- `PgUp` / `PgDn` and the mouse wheel scroll the chat\n\n"
    "## Providers & models\n"
    "- `/provider` - interactive provider list\n"
    "- `/provider <id>` - activate a provider\n"
    "- `/provider add <id> <gemini|openai|anthropic> [base_url]`\n"
    "- `/provider del <id>`\n"
    "- `/api [key]` - set the API key for the active provider\n"
    "- `/baseurl [url]` - set the API base URL\n"
    "- `/models [filter]` - fetch and choose a model\n"
    "- `/model <name>` - set a model directly\n\n"
    "## Contexts (Markdown)\n"
    "- `/context` or `/context list` - list contexts\n"
    "- `/context new <name>` - create a Markdown context and open the editor\n"
    "- `/context edit [name]` - edit a context\n"
    "- `/context use <name|path>` - activate a context\n"
    "- `/context off [name]` - deactivate one or all contexts\n"
    "- `/context show [name]` - render a context in the chat\n"
    "- `/context rm <name>` - delete a context\n\n"
    "## Files, shell & workspace\n"
    "- `/cd [path]` - change the working directory\n"
    "- `/pwd` - show the working directory\n"
    "- `/run <command>` - run a command yourself (with confirmation)\n"
    "- `/autoapply on|off` - write AI files without a confirmation prompt\n\n"
    "## AI tool syntax\n"
    "The AI creates files with a fenced block whose info string contains the "
    "target path:\n\n"
    "```c filename=src/example.c\n"
    "/* complete file content */\n"
    "```\n\n"
    "It runs commands with a block tagged `run`:\n\n"
    "```run\n"
    "ls -la\n"
    "```\n";

static char *trim_dup(const char *s) {
    if (!s) return xstrdup("");
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) n--;
    char *out = malloc(n + 1);
    if (!out) return xstrdup("");
    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

static void cd_command(const char *path) {
    char target[PATH_MAX * 2];
    if (!path || !*path) {
        const char *home = getenv("HOME");
        copy_str(target, sizeof(target), home ? home : "/");
    } else {
        expand_path(path, target, sizeof(target));
    }
    char norm[PATH_MAX * 2];
    normalize_path(target, norm, sizeof(norm));
    struct stat st;
    if (stat(norm, &st) != 0 || !S_ISDIR(st.st_mode)) {
        add_system("Not a directory: %s", norm);
        return;
    }
    if (chdir(norm) != 0) {
        add_system("Could not change directory: %s", norm);
        return;
    }
    if (!getcwd(g_cwd, sizeof(g_cwd))) {
        add_system("Could not read the current directory.");
        return;
    }
    add_system("Working directory: `%s`", g_cwd);
    set_status("cwd: %s", g_cwd);
}

static void run_user_command(const char *cmd) {
    if (!cmd || !*cmd) {
        add_system("Usage: /run <command>");
        return;
    }
    if (!safety_check(cmd)) {
        add_system("[Safety] Command blocked: %s", cmd);
        return;
    }
    char body[8192];
    snprintf(body, sizeof(body), "cwd: %s\n\n%s", g_cwd, cmd);
    if (!confirm_popup("Run command", body, "Run this command? [y/N]")) {
        set_status("Cancelled.");
        return;
    }
    char *out = NULL;
    int code = -1;
    int rc = execute_shell(cmd, &out, &code);
    if (rc == 0)
        chat_addf(MSG_TOOL, "shell", "$ %s\n%s\n[exit %d]", cmd,
                  out ? out : "", code);
    else
        chat_addf(MSG_TOOL, "shell", "$ %s\n%s", cmd,
                  out ? out : "execution failed");
    free(out);
    set_status("Command finished.");
}

static void handle_command(const char *line) {
    if (!line) return;
    char *copy = trim_dup(line);
    if (copy[0] != '/') {
        free(copy);
        return;
    }
    char *body = copy + 1;
    char *sp = body;
    while (*sp && !isspace((unsigned char)*sp)) sp++;
    char *args = sp;
    if (*sp) {
        *sp = '\0';
        args = sp + 1;
        while (*args && isspace((unsigned char)*args)) args++;
    }

    if (strcasecmp(body, "help") == 0 || strcmp(body, "?") == 0) {
        chat_add(MSG_RAW, "Help", HELP_TEXT);
    } else if (strcasecmp(body, "exit") == 0 ||
               strcasecmp(body, "quit") == 0) {
        g_quit = 1;
    } else if (strcasecmp(body, "clear") == 0 ||
               strcasecmp(body, "reset") == 0 ||
               strcasecmp(body, "new") == 0) {
        chat_clear();
        ai_context_clear(&g_ctx);
        add_system("Chat and AI history cleared.");
        set_status("Cleared.");
    } else if (strcasecmp(body, "provider") == 0 ||
               strcasecmp(body, "providers") == 0) {
        if (!args || !*args) {
            provider_menu();
        } else {
            char *a = args;
            char *save = NULL;
            char *sub = strtok_r(a, " \t", &save);
            if (sub && strcasecmp(sub, "add") == 0) {
                char *id = strtok_r(NULL, " \t", &save);
                char *kind = strtok_r(NULL, " \t", &save);
                char *base = save ? save : "";
                while (*base == ' ' || *base == '\t') base++;
                if (!id || !kind) {
                    add_system("Usage: /provider add <id> <gemini|openai|anthropic> [base_url]");
                } else {
                    ProviderKind k = provider_kind_parse(kind);
                    if (config_add_provider(id, k, base) &&
                        config_set_active_provider(id)) {
                        add_system("Provider added and activated: %s", id);
                        set_status("Provider: %s", id);
                    } else {
                        add_system("Could not add provider '%s'.", id);
                    }
                }
            } else if (sub && strcasecmp(sub, "del") == 0) {
                char *id = strtok_r(NULL, " \t", &save);
                if (!id) {
                    add_system("Usage: /provider del <id>");
                } else if (config_remove_provider(id)) {
                    add_system("Provider removed: %s", id);
                } else {
                    add_system("Could not remove provider: %s", id);
                }
            } else {
                ProviderConfig *p = config_provider_find(args);
                if (p) {
                    config_set_active_provider(p->id);
                    add_system("Provider: %s", p->id);
                    set_status("Provider: %s", p->id);
                } else {
                    add_system("Unknown provider: %s", args);
                }
            }
        }
    } else if (strcasecmp(body, "api") == 0 ||
               strcasecmp(body, "key") == 0) {
        ProviderConfig *p = config_provider_active();
        if (!p) {
            add_system("No provider selected.");
        } else if (args && *args) {
            copy_str(p->api_key, sizeof(p->api_key), args);
            p->key_from_env = 0;
            config_save();
            add_system("API key saved for %s.", p->id);
        } else {
            api_prompt();
        }
    } else if (strcasecmp(body, "baseurl") == 0 ||
               strcasecmp(body, "url") == 0) {
        ProviderConfig *p = config_provider_active();
        if (!p) {
            add_system("No provider selected.");
        } else if (args && *args) {
            copy_str(p->base_url, sizeof(p->base_url), args);
            config_save();
            add_system("Base URL saved.");
        } else {
            baseurl_prompt();
        }
    } else if (strcasecmp(body, "model") == 0) {
        model_set(args && *args ? args : NULL);
    } else if (strcasecmp(body, "models") == 0) {
        model_prompt(args && *args ? args : NULL);
    } else if (strcasecmp(body, "context") == 0 ||
               strcasecmp(body, "contexts") == 0) {
        if (!args || !*args || strcasecmp(args, "list") == 0) {
            context_list();
        } else {
            char *a = args;
            char *save = NULL;
            char *sub = strtok_r(a, " \t", &save);
            char *rest = save;
            if (rest) {
                while (*rest == ' ' || *rest == '\t') rest++;
            }
            if (!sub) {
                context_list();
            } else if (strcasecmp(sub, "new") == 0) {
                context_new(rest && *rest ? rest : NULL);
            } else if (strcasecmp(sub, "edit") == 0) {
                context_edit(rest && *rest ? rest : NULL);
            } else if (strcasecmp(sub, "use") == 0 ||
                       strcasecmp(sub, "add") == 0) {
                if (rest && *rest) context_use(rest);
                else add_system("Usage: /context use <name|path>");
            } else if (strcasecmp(sub, "off") == 0) {
                context_off(rest && *rest ? rest : NULL);
            } else if (strcasecmp(sub, "show") == 0) {
                context_show(rest && *rest ? rest : NULL);
            } else if (strcasecmp(sub, "rm") == 0 ||
                       strcasecmp(sub, "delete") == 0) {
                context_remove(rest && *rest ? rest : NULL);
            } else {
                add_system("Unknown context command: %s", sub);
            }
        }
    } else if (strcasecmp(body, "cd") == 0) {
        cd_command(args && *args ? args : NULL);
    } else if (strcasecmp(body, "pwd") == 0) {
        add_system("Working directory: `%s`", g_cwd);
    } else if (strcasecmp(body, "run") == 0 ||
               strcasecmp(body, "sh") == 0) {
        run_user_command(args);
    } else if (strcasecmp(body, "autoapply") == 0) {
        if (args && *args) {
            if (strcasecmp(args, "on") == 0) g_auto_apply = 1;
            else if (strcasecmp(args, "off") == 0) g_auto_apply = 0;
        } else {
            g_auto_apply = !g_auto_apply;
        }
        add_system("Auto-apply file writes: %s", g_auto_apply ? "ON" : "OFF");
        set_status("Auto-apply: %s", g_auto_apply ? "on" : "off");
    } else {
        add_system("Unknown command: /%s  (use /help)", body);
    }
    free(copy);
}

/* ── submit / input handling ─────────────────────────────────────────────── */

static void handle_submit(void) {
    char *text = trim_dup(g_input);
    if (!text[0]) {
        free(text);
        input_reset();
        return;
    }
    int secret = (strncasecmp(text, "/api ", 5) == 0 ||
                  strncasecmp(text, "/key ", 5) == 0);
    if (!secret) history_add(text);
    input_reset();
    layout_windows();
    render_all();

    if (text[0] == '/') {
        handle_command(text);
        mark_dirty();
        render_all();
        free(text);
        return;
    }

    chat_add(MSG_USER, "You", text);
    mark_dirty();
    draw_chat();
    send_to_ai(text);
    free(text);
}

/* ── init / event loop / cleanup ─────────────────────────────────────────── */

void ui_init(void) {
    initscr();
    cbreak();
    noecho();
    nonl();
    keypad(stdscr, TRUE);
    curs_set(1);

    init_colors();
    mousemask(ALL_MOUSE_EVENTS, NULL);
    mouseinterval(0);

    if (!getcwd(g_cwd, sizeof(g_cwd)))
        copy_str(g_cwd, sizeof(g_cwd), ".");

    getmaxyx(stdscr, g_term_h, g_term_w);
    if (g_term_w < 20) g_term_w = 20;
    if (g_term_h < 6) g_term_h = 6;

    g_has_timeout = (access("/usr/bin/timeout", X_OK) == 0);

    ai_context_init(&g_ctx);
    render_buffer_init(&g_rendered);
    input_reserve(256);
    if (g_input) g_input[0] = '\0';
    g_input_len = g_cursor = 0;

    load_saved_contexts();
    layout_windows();
    g_history_pos = g_history_count;

    ProviderConfig *p = config_provider_active();
    size_t len = 0;
    char *welcome = NULL;
    str_appendf(&welcome, &len,
                "# Welcome to SnowFox AI\n\n"
                "Provider: **%s**  ·  Model: `%s`\n\n"
                "Type a prompt, or `/help` for commands.\n\n"
                "- `Enter` send  ·  `Ctrl+J` newline\n"
                "- `PgUp`/`PgDn` or mouse wheel scroll\n"
                "- `/provider`, `/api`, `/models`, `/context`, `/cd`\n",
                p ? p->id : "none", p ? p->model : "none");
    chat_add(MSG_RAW, "Welcome", welcome ? welcome : "");
    free(welcome);

    if (p && !p->api_key[0]) {
        add_system("No API key for '%s'. Use /api to set one, "
                   "or /provider to choose another provider.", p->id);
    }
    if (g_context_count > 0) {
        char list[512] = "";
        for (int i = 0; i < g_context_count; i++) {
            char name[128];
            base_no_ext(g_contexts[i], name, sizeof(name));
            if (i > 0) strncat(list, ", ", sizeof(list) - strlen(list) - 1);
            strncat(list, name, sizeof(list) - strlen(list) - 1);
        }
        add_system("Active contexts: %s", list);
    }

    set_status("Ready");
    render_all();
}

static void handle_mouse(void) {
    MEVENT ev;
    if (getmouse(&ev) != OK) return;
    if (ev.bstate & BUTTON4_PRESSED) {
        chat_scroll(-3);
        return;
    }
    if (ev.bstate & BUTTON5_PRESSED) {
        chat_scroll(3);
        return;
    }
    if (ev.bstate & (BUTTON1_CLICKED | BUTTON1_PRESSED)) {
        if (!g_input_win) return;
        int iy, ix;
        getbegyx(g_input_win, iy, ix);
        int ih = getmaxy(g_input_win), iw = getmaxx(g_input_win);
        if (ev.y >= iy + 1 && ev.y < iy + ih - 1 &&
            ev.x >= ix + 2 && ev.x < ix + iw - 1) {
            int width = g_term_w - 4;
            if (width < 1) width = 1;
            VisualLine *lines = NULL;
            int count = 0;
            input_visual_lines(g_input, g_input_len, width, &lines, &count);
            int line = (ev.y - iy - 1) + g_input_scroll;
            if (line < 0) line = 0;
            if (line >= count) line = count - 1;
            int col = ev.x - ix - 4;
            if (col < 0) col = 0;
            g_cursor = input_byte_at_col(g_input, lines[line], col);
            free(lines);
            draw_input();
        }
    }
}

void ui_loop(void) {
    while (!g_quit) {
        if (!g_input_win) {
            layout_windows();
            if (!g_input_win) break;
            render_all();
        }
        int ch = wgetch(g_input_win);
        if (ch == ERR) continue;

        if (ch == KEY_RESIZE) {
            layout_windows();
            mark_dirty();
            render_all();
            continue;
        }
        if (ch == KEY_MOUSE) {
            handle_mouse();
            continue;
        }
        if (ch == KEY_PPAGE) {
            chat_scroll(-chat_visible_height());
            continue;
        }
        if (ch == KEY_NPAGE) {
            chat_scroll(chat_visible_height());
            continue;
        }

        int old_h = g_input_h;

        if (ch == '\r' || ch == KEY_ENTER) {
            handle_submit();
            continue;
        }
        if (ch == '\n' || ch == 10) {
            input_insert_bytes("\n", 1);
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            input_backspace();
        } else if (ch == KEY_DC) {
            input_delete();
        } else if (ch == KEY_LEFT) {
            input_move_left();
        } else if (ch == KEY_RIGHT) {
            input_move_right();
        } else if (ch == KEY_HOME) {
            input_home_line();
        } else if (ch == KEY_END) {
            input_end_line();
        } else if (ch == KEY_UP) {
            if (!input_vertical_move(-1)) history_prev();
        } else if (ch == KEY_DOWN) {
            if (!input_vertical_move(1)) history_next();
        } else if (ch == 1) { /* Ctrl+A */
            g_cursor = 0;
        } else if (ch == 5) { /* Ctrl+E */
            g_cursor = g_input_len;
        } else if (ch == 11) { /* Ctrl+K */
            input_kill_to_end();
        } else if (ch == 21) { /* Ctrl+U */
            input_kill_line();
        } else if (ch == 23) { /* Ctrl+W */
            input_delete_word();
        } else if (ch == 12) { /* Ctrl+L */
            clearok(curscr, TRUE);
            mark_dirty();
            render_all();
            continue;
        } else if (ch == 3) { /* Ctrl+C */
            input_clear();
        } else if (ch == 16) { /* Ctrl+P */
            history_prev();
        } else if (ch == 14) { /* Ctrl+N */
            history_next();
        } else if (ch == '\t') {
            input_insert_bytes("    ", 4);
        } else if (ch >= 32 && ch < 127) {
            char c = (char)ch;
            input_insert_bytes(&c, 1);
        } else if (ch >= 128) {
            char c = (char)ch;
            input_insert_bytes(&c, 1);
        } else {
            continue;
        }

        layout_windows();
        if (g_input_h != old_h) render_all();
        else draw_input();
    }
}

void ui_cleanup(void) {
    ai_context_free(&g_ctx);
    chat_free();
    render_buffer_free(&g_rendered);
    free(g_input);
    g_input = NULL;
    for (int i = 0; i < g_history_count; i++) free(g_history[i]);
    g_history_count = 0;
    free(g_history_draft);
    g_history_draft = NULL;
    if (g_chat_win) delwin(g_chat_win);
    if (g_input_win) delwin(g_input_win);
    if (g_info_win) delwin(g_info_win);
    if (g_status_win) delwin(g_status_win);
    g_chat_win = g_input_win = g_info_win = g_status_win = NULL;
    endwin();
}


