#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>

#include "parser.h"

#define MAX_FILES 64
#define MAX_COMMANDS 64
#define MAX_FILE_CONTENT (2 * 1024 * 1024)
#define MAX_COMMAND_LEN (64 * 1024)

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} PBuf;

static void pbuf_append(PBuf *b, const char *s, size_t n) {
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

static void pbuf_puts(PBuf *b, const char *s) {
    if (s) pbuf_append(b, s, strlen(s));
}

static void pbuf_free(PBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static void copy_str(char *dst, size_t size, const char *src) {
    if (!dst || size == 0) return;
    if (!src) src = "";
    snprintf(dst, size, "%s", src);
}

static char *trim_dup(const char *s) {
    if (!s) return strdup("");
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) n--;
    char *out = malloc(n + 1);
    if (!out) return NULL;
    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

static void strip_wrapping(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ':' || isspace((unsigned char)s[n - 1])))
        s[--n] = '\0';
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t' || s[start] == '#' ||
           s[start] == '>' || s[start] == '-' || s[start] == '*' ||
           s[start] == '_' || s[start] == '`' || s[start] == '"' ||
           s[start] == '\'')
        start++;
    if (start > 0) memmove(s, s + start, strlen(s + start) + 1);
    n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '*' ||
                     s[n - 1] == '_' || s[n - 1] == '`' || s[n - 1] == '"' ||
                     s[n - 1] == '\'' || s[n - 1] == ':'))
        s[--n] = '\0';
}

static int known_filename(const char *s) {
    static const char *names[] = {
        "Makefile", "makefile", "GNUmakefile", "Dockerfile",
        "CMakeLists.txt", "LICENSE", "README", "README.md",
        "Cargo.toml", "package.json", "tsconfig.json", ".gitignore", NULL
    };
    for (int i = 0; names[i]; i++)
        if (strcmp(s, names[i]) == 0) return 1;
    return 0;
}

static int looks_like_path(const char *token) {
    if (!token) return 0;
    char tmp[1024];
    copy_str(tmp, sizeof(tmp), token);
    strip_wrapping(tmp);
    if (!tmp[0]) return 0;
    if (strchr(tmp, ' ')) return 0;
    if (strncmp(tmp, "http://", 7) == 0 || strncmp(tmp, "https://", 8) == 0)
        return 0;
    if (tmp[0] == '-') return 0;
    if (known_filename(tmp)) return 1;
    if (strchr(tmp, '/') || strchr(tmp, '\\')) return 1;

    const char *dot = strrchr(tmp, '.');
    if (!dot || dot == tmp) return 0;
    const char *ext = dot + 1;
    size_t n = strlen(ext);
    if (n < 1 || n > 12) return 0;
    for (size_t i = 0; i < n; i++) {
        if (!(isalnum((unsigned char)ext[i]) || ext[i] == '+' ||
              ext[i] == '#' || ext[i] == '-'))
            return 0;
    }
    return 1;
}

static int is_run_language(const char *lang) {
    if (!lang) return 0;
    return strcasecmp(lang, "run") == 0 ||
           strcasecmp(lang, "cmd") == 0 ||
           strcasecmp(lang, "command") == 0 ||
           strcasecmp(lang, "shell-run") == 0 ||
           strcasecmp(lang, "sh-run") == 0 ||
           strcasecmp(lang, "bash-run") == 0 ||
           strcasecmp(lang, "terminal") == 0 ||
           strcasecmp(lang, "execute") == 0;
}

static void normalize_language(char *lang) {
    if (!lang) return;
    while (*lang == '.' || *lang == '{' || *lang == '}' || *lang == ' ')
        memmove(lang, lang + 1, strlen(lang));
    size_t n = strlen(lang);
    while (n > 0 && (lang[n - 1] == '}' || lang[n - 1] == ' ' ||
                     lang[n - 1] == '\r' || lang[n - 1] == '\n'))
        lang[--n] = '\0';
    if (strncasecmp(lang, "language-", 9) == 0)
        memmove(lang, lang + 9, strlen(lang + 9) + 1);
    for (char *p = lang; *p; p++) *p = (char)tolower((unsigned char)*p);
}

void parse_fence_info(const char *info, char *language, size_t langsz,
                      char *path, size_t pathsz) {
    if (language && langsz) language[0] = '\0';
    if (path && pathsz) path[0] = '\0';
    if (!info) return;

    char buf[2048];
    copy_str(buf, sizeof(buf), info);
    size_t n = strlen(buf);
    while (n > 0 && isspace((unsigned char)buf[n - 1])) buf[--n] = '\0';
    char *p = buf;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '{') {
        p++;
        n = strlen(p);
        while (n > 0 && (p[n - 1] == '}' || isspace((unsigned char)p[n - 1])))
            p[--n] = '\0';
    }

    int token_index = 0;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        char token[1024];
        size_t ti = 0;
        char quote = 0;
        while (*p && ti + 1 < sizeof(token)) {
            if (quote) {
                if (*p == quote) { quote = 0; p++; continue; }
                token[ti++] = *p++;
            } else if (*p == '"' || *p == '\'') {
                quote = *p++;
            } else if (isspace((unsigned char)*p)) {
                break;
            } else {
                token[ti++] = *p++;
            }
        }
        token[ti] = '\0';
        if (!token[0]) continue;

        char *eq = strchr(token, '=');
        if (eq) {
            *eq = '\0';
            char *key = token;
            char *val = eq + 1;
            while (*val == '"' || *val == '\'') val++;
            size_t vn = strlen(val);
            while (vn > 0 && (val[vn - 1] == '"' || val[vn - 1] == '\''))
                val[--vn] = '\0';
            if (strcasecmp(key, "filename") == 0 ||
                strcasecmp(key, "file") == 0 ||
                strcasecmp(key, "path") == 0 ||
                strcasecmp(key, "filepath") == 0 ||
                strcasecmp(key, "name") == 0 ||
                strcasecmp(key, "title") == 0) {
                if (val[0] && path && pathsz)
                    copy_str(path, pathsz, val);
            } else if (strcasecmp(key, "lang") == 0 ||
                       strcasecmp(key, "language") == 0) {
                if (val[0] && language && langsz)
                    copy_str(language, langsz, val);
            }
            token_index++;
            continue;
        }

        char *colon = strchr(token, ':');
        if (colon && token_index == 0 && language && langsz && path && pathsz &&
            !language[0] && !path[0]) {
            *colon = '\0';
            char *right = colon + 1;
            if (looks_like_path(right)) {
                copy_str(language, langsz, token);
                copy_str(path, pathsz, right);
                token_index++;
                continue;
            }
            *colon = ':';
        }

        if (token_index == 0 && language && langsz && !language[0] &&
            !looks_like_path(token)) {
            copy_str(language, langsz, token);
        } else if (path && pathsz && !path[0] && looks_like_path(token)) {
            copy_str(path, pathsz, token);
        } else if (token_index == 0 && language && langsz && !language[0]) {
            copy_str(language, langsz, token);
        }
        token_index++;
    }

    if (language) normalize_language(language);
    if (path) {
        strip_wrapping(path);
        if (strcmp(path, "-") == 0 || strcmp(path, "none") == 0) path[0] = '\0';
    }
}

/* ── action lists ───────────────────────────────────────────────────────── */

void parsed_actions_init(ParsedActions *a) {
    memset(a, 0, sizeof(*a));
}

void parsed_actions_free(ParsedActions *a) {
    if (!a) return;
    for (int i = 0; i < a->file_count; i++) {
        free(a->files[i].path);
        free(a->files[i].content);
        free(a->files[i].language);
    }
    free(a->files);
    for (int i = 0; i < a->command_count; i++)
        free(a->commands[i]);
    free(a->commands);
    memset(a, 0, sizeof(*a));
}

static void add_file(ParsedActions *a, const char *path, const char *content,
                     const char *language) {
    if (!path || !*path || a->file_count >= MAX_FILES) return;
    size_t clen = content ? strlen(content) : 0;
    if (clen > MAX_FILE_CONTENT) clen = MAX_FILE_CONTENT;

    for (int i = 0; i < a->file_count; i++) {
        if (strcmp(a->files[i].path, path) == 0) {
            free(a->files[i].content);
            free(a->files[i].language);
            a->files[i].content = malloc(clen + 1);
            if (a->files[i].content) {
                if (content && clen) memcpy(a->files[i].content, content, clen);
                a->files[i].content[clen] = '\0';
            }
            a->files[i].language = strdup(language ? language : "");
            return;
        }
    }

    ParsedFile *n = realloc(a->files, (size_t)(a->file_count + 1) * sizeof(ParsedFile));
    if (!n) return;
    a->files = n;
    ParsedFile *f = &a->files[a->file_count++];
    f->path = strdup(path);
    f->content = malloc(clen + 1);
    if (f->content) {
        if (content && clen) memcpy(f->content, content, clen);
        f->content[clen] = '\0';
    }
    f->language = strdup(language ? language : "");
}

static void add_command(ParsedActions *a, const char *cmd) {
    if (!cmd || !*cmd || a->command_count >= MAX_COMMANDS) return;
    char *trimmed = trim_dup(cmd);
    if (!trimmed || !trimmed[0]) { free(trimmed); return; }
    if (strlen(trimmed) > MAX_COMMAND_LEN) trimmed[MAX_COMMAND_LEN] = '\0';
    char **n = realloc(a->commands, (size_t)(a->command_count + 1) * sizeof(char *));
    if (!n) { free(trimmed); return; }
    a->commands = n;
    a->commands[a->command_count++] = trimmed;
}

static const char *canvas_ext(const char *mode) {
    if (!mode) return "txt";
    if (strcasecmp(mode, "c") == 0 || strcasecmp(mode, "code") == 0) return "c";
    if (strcasecmp(mode, "py") == 0 || strcasecmp(mode, "python") == 0) return "py";
    if (strcasecmp(mode, "sh") == 0 || strcasecmp(mode, "bash") == 0) return "sh";
    if (strcasecmp(mode, "html") == 0) return "html";
    if (strcasecmp(mode, "json") == 0) return "json";
    if (strcasecmp(mode, "md") == 0 || strcasecmp(mode, "markdown") == 0) return "md";
    if (strcasecmp(mode, "js") == 0 || strcasecmp(mode, "javascript") == 0) return "js";
    if (strcasecmp(mode, "css") == 0) return "css";
    if (strcasecmp(mode, "rs") == 0 || strcasecmp(mode, "rust") == 0) return "rs";
    if (strcasecmp(mode, "go") == 0) return "go";
    return "txt";
}

static void parse_canvas_line(const char *line, ParsedActions *out) {
    const char *p = strstr(line, "create-canvas");
    if (!p) return;
    p = strstr(p, "mode:");
    if (!p) return;
    p += 5;
    while (*p == ' ') p++;
    const char *mode_start = p;
    while (*p && *p != ' ' && *p != '\'') p++;
    char mode[32];
    size_t mlen = (size_t)(p - mode_start);
    if (mlen >= sizeof(mode)) mlen = sizeof(mode) - 1;
    memcpy(mode, mode_start, mlen);
    mode[mlen] = '\0';

    while (*p == ' ') p++;
    char *content = NULL;
    if (*p == '\'') {
        p++;
        const char *end = strchr(p, '\'');
        if (end) content = strndup(p, (size_t)(end - p));
        else content = strdup(p);
    } else if (*p == '"') {
        p++;
        const char *end = strchr(p, '"');
        if (end) content = strndup(p, (size_t)(end - p));
        else content = strdup(p);
    } else {
        content = strdup(p);
    }

    if (content) {
        static int counter = 0;
        char path[128];
        snprintf(path, sizeof(path), "snowfox_canvas_%ld_%d.%s",
                 (long)time(NULL), ++counter, canvas_ext(mode));
        add_file(out, path, content, canvas_ext(mode));
        free(content);
    }
}

static void parse_legacy_run(const char *line, ParsedActions *out) {
    const char *p = line;
    while (*p && isspace((unsigned char)*p)) p++;
    if (strncmp(p, "run", 3) != 0) return;
    p += 3;

    /*
     * Only accept explicit forms:  run: <cmd>   run '<cmd>'   run "<cmd>"
     * A bare "run the tests" is prose, not an action.
     */
    if (*p == ':') {
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p) add_command(out, p);
        return;
    }
    if (*p != ' ' && *p != '\t') return;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '\'' && *p != '"' && *p != '`') return;

    char quote = *p++;
    const char *end = strchr(p, quote);
    char *cmd = end ? strndup(p, (size_t)(end - p)) : strdup(p);
    if (cmd) {
        add_command(out, cmd);
        free(cmd);
    }
}

static int starts_with_label(const char *s, const char *word) {
    size_t n = strlen(word);
    if (strncasecmp(s, word, n) != 0) return 0;
    return s[n] == '\0' || s[n] == ':' || s[n] == '=' ||
           isspace((unsigned char)s[n]);
}

/*
 * Recognizes an explicit file label such as:
 *   File: src/main.c
 *   filename = "src/main.c"
 *   create-file src/main.c
 *   **src/main.c**
 * A bare path on its own line is accepted as a label, but prose that merely
 * mentions a path is not.  This keeps code examples from being written out
 * accidentally.
 */
static int pending_path_from_line(const char *line, char *out, size_t outsz) {
    if (!line) return 0;
    char tmp[1024];
    copy_str(tmp, sizeof(tmp), line);
    char *s = tmp;
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) return 0;

    static const char *labels[] = {
        "create-file", "filename", "file", "path", "target", "write",
        "save as", NULL
    };
    for (int i = 0; labels[i]; i++) {
        if (!starts_with_label(s, labels[i])) continue;
        const char *r = s + strlen(labels[i]);
        while (*r && (*r == ':' || *r == '=' || isspace((unsigned char)*r)))
            r++;
        char cand[1024];
        copy_str(cand, sizeof(cand), r);
        strip_wrapping(cand);
        if (cand[0] && looks_like_path(cand)) {
            copy_str(out, outsz, cand);
            return 1;
        }
        return 0;
    }

    char cand[1024];
    copy_str(cand, sizeof(cand), s);
    strip_wrapping(cand);
    if (cand[0] && strlen(cand) < 300 && looks_like_path(cand)) {
        copy_str(out, outsz, cand);
        return 1;
    }
    return 0;
}

static void finish_fence(ParsedActions *out, int kind, const char *path,
                         const char *lang, PBuf *content) {
    if (kind == 1 && path && *path && content) {
        size_t n = content->len;
        if (n > 0 && content->data[n - 1] != '\n') pbuf_puts(content, "\n");
        add_file(out, path, content->data, lang);
    } else if (kind == 2 && content) {
        add_command(out, content->data);
    }
}

void parse_ai_actions(const char *text, ParsedActions *out) {
    parsed_actions_init(out);
    if (!text) return;

    int in_fence = 0;
    int fence_ticks = 0;
    char fence_char = '`';
    int fence_kind = 0; /* 0 display, 1 file, 2 command */
    char fence_path[1024] = "";
    char fence_lang[64] = "";
    char pending_path[1024] = "";
    PBuf fence_content = {0};

    const char *p = text;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char *line = malloc(len + 1);
        if (!line) break;
        memcpy(line, p, len);
        line[len] = '\0';

        if (!in_fence) {
            char *trimmed = trim_dup(line);
            char *scan = trimmed ? trimmed : line;
            while (*scan && isspace((unsigned char)*scan)) scan++;

            int ticks = 0;
            char fc = 0;
            if (*scan == '`' || *scan == '~') {
                fc = *scan;
                while (scan[ticks] == fc) ticks++;
            }

            if (ticks >= 3) {
                char info[2048];
                copy_str(info, sizeof(info), scan + ticks);
                char lang[64] = "";
                char path[1024] = "";
                parse_fence_info(info, lang, sizeof(lang), path, sizeof(path));
                if (is_run_language(lang)) {
                    fence_kind = 2;
                    path[0] = '\0';
                    pending_path[0] = '\0';
                } else if (path[0]) {
                    fence_kind = 1;
                    pending_path[0] = '\0';
                } else if (pending_path[0]) {
                    fence_kind = 1;
                    copy_str(path, sizeof(path), pending_path);
                    pending_path[0] = '\0';
                } else {
                    fence_kind = 0;
                }
                in_fence = 1;
                fence_ticks = ticks;
                fence_char = fc;
                copy_str(fence_path, sizeof(fence_path), path);
                copy_str(fence_lang, sizeof(fence_lang), lang);
                pbuf_free(&fence_content);
            } else {
                parse_legacy_run(scan, out);
                parse_canvas_line(scan, out);

                char candidate[1024];
                if (pending_path_from_line(scan, candidate, sizeof(candidate)))
                    copy_str(pending_path, sizeof(pending_path), candidate);
                else if (*scan)
                    pending_path[0] = '\0';
            }
            free(trimmed);
        } else {
            const char *scan = line;
            while (*scan == ' ' || *scan == '\t') scan++;
            int ticks = 0;
            while (scan[ticks] == fence_char) ticks++;
            int closing = 0;
            if (ticks >= fence_ticks) {
                const char *rest = scan + ticks;
                while (*rest == ' ' || *rest == '\t') rest++;
                if (*rest == '\0' || *rest == '\r') closing = 1;
            }
            if (closing) {
                finish_fence(out, fence_kind, fence_path, fence_lang, &fence_content);
                in_fence = 0;
                fence_kind = 0;
                fence_path[0] = '\0';
                fence_lang[0] = '\0';
                pbuf_free(&fence_content);
            } else {
                pbuf_puts(&fence_content, line);
                pbuf_puts(&fence_content, "\n");
            }
        }

        free(line);
        p = nl ? nl + 1 : NULL;
    }

    if (in_fence)
        finish_fence(out, fence_kind, fence_path, fence_lang, &fence_content);

    pbuf_free(&fence_content);
}
