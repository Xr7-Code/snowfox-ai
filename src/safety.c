#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "safety.h"

/*
 * SnowFox safety backstop.
 *
 * This is deliberately narrow: every command is already shown to the user for
 * confirmation.  The checks here only reject commands that are almost always
 * catastrophic (recursive deletion of system roots, disk wiping, fork bombs,
 * pipe-to-shell downloads, reverse shells, ...).  Ordinary developer commands
 * such as `python -c`, `dd if=image of=disk.img`, `fdisk -l` and `base64 -d`
 * must keep working.
 */

#define MAX_TOKENS 512

typedef struct {
    char *buf;
    char ops[MAX_TOKENS][3];
    int op_count;
    char *items[MAX_TOKENS];
    int count;
} TokenList;

static int is_operator_token(const char *s) {
    return s && s[0] && s[1] == '\0' &&
           (s[0] == ';' || s[0] == '|' || s[0] == '&' ||
            s[0] == '(' || s[0] == ')');
}

static int is_operator2(const char *s) {
    return s && ((s[0] == '&' && s[1] == '&') ||
                 (s[0] == '|' && s[1] == '|'));
}

static void strip_token(char *s) {
    size_t n = strlen(s);
    while (n > 0) {
        char c = s[n - 1];
        if (c == '\'' || c == '"' || c == ')' || c == ']' ||
            c == ';' || c == '|' || c == '&')
            s[--n] = '\0';
        else
            break;
    }
    size_t start = 0;
    while (s[start] == '\'' || s[start] == '"' ||
           s[start] == '(' || s[start] == '[')
        start++;
    if (start > 0) memmove(s, s + start, strlen(s + start) + 1);
}

static void tokenize(const char *cmd, TokenList *t) {
    memset(t, 0, sizeof(*t));
    t->buf = strdup(cmd ? cmd : "");
    if (!t->buf) return;

    for (char *p = t->buf; *p; ) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        if (strchr(";|&()", *p)) {
            int len = 1;
            char c = *p;
            if ((c == '&' || c == '|') && p[1] == c) len = 2;
            if (t->count < MAX_TOKENS && t->op_count < MAX_TOKENS) {
                memcpy(t->ops[t->op_count], p, (size_t)len);
                t->ops[t->op_count][len] = '\0';
                t->items[t->count++] = t->ops[t->op_count++];
            }
            p += len;
            continue;
        }

        char *start = p;
        while (*p && !isspace((unsigned char)*p) &&
               !strchr(";|&()", *p))
            p++;
        char saved = *p;
        *p = '\0';
        strip_token(start);
        if (*start && t->count < MAX_TOKENS)
            t->items[t->count++] = start;
        if (saved) {
            int len = 1;
            if ((saved == '&' || saved == '|') && p[1] == saved) len = 2;
            if (t->count < MAX_TOKENS && t->op_count < MAX_TOKENS) {
                t->ops[t->op_count][0] = saved;
                if (len == 2) {
                    t->ops[t->op_count][1] = saved;
                    t->ops[t->op_count][2] = '\0';
                } else {
                    t->ops[t->op_count][1] = '\0';
                }
                t->items[t->count++] = t->ops[t->op_count++];
            }
            p += len;
        }
    }
}

static void tokens_free(TokenList *t) {
    free(t->buf);
    t->buf = NULL;
    t->count = 0;
}

static const char *base_name(const char *tok) {
    if (!tok) return "";
    const char *slash = strrchr(tok, '/');
    return slash ? slash + 1 : tok;
}

static int path_within(const char *path, const char *dir) {
    if (!path || !dir || !*dir) return 0;
    size_t n = strlen(dir);
    if (n == 1 && dir[0] == '/') return path[0] == '/';
    if (strncmp(path, dir, n) != 0) return 0;
    return path[n] == '\0' || path[n] == '/';
}

static int path_is_dangerous(const char *p) {
    if (!p || !*p) return 0;

    if (strcmp(p, "/") == 0 || strcmp(p, "/*") == 0 ||
        strcmp(p, "/.*") == 0 ||
        strcmp(p, "~") == 0 || strcmp(p, "~/") == 0 ||
        strcmp(p, "~/*") == 0 ||
        strcmp(p, "$home") == 0 || strcmp(p, "${home}") == 0 ||
        strcmp(p, "$home/") == 0 || strcmp(p, "$home/*") == 0 ||
        strcmp(p, "${home}/*") == 0 ||
        strcmp(p, "*") == 0 || strcmp(p, ".*") == 0 ||
        strcmp(p, ".") == 0 || strcmp(p, "./") == 0 ||
        strcmp(p, "./*") == 0 || strcmp(p, "..") == 0 ||
        strcmp(p, "../") == 0 || strcmp(p, "../*") == 0)
        return 1;

    /* Never delete the user's home directory itself. */
    const char *home = getenv("HOME");
    if (home && *home) {
        size_t hn = strlen(home);
        if (strncmp(p, home, hn) == 0 &&
            (p[hn] == '\0' || (p[hn] == '/' && (p[hn + 1] == '\0' ||
                                                p[hn + 1] == '*'))))
            return 1;
    }

    static const char *roots[] = {
        "/etc", "/usr", "/bin", "/sbin", "/lib", "/lib64", "/boot",
        "/dev", "/proc", "/sys", "/run", "/var/lib", "/var/log",
        "/System", "/Library", "/Users", "/private/etc", "/private/var",
        NULL
    };
    for (int i = 0; roots[i]; i++) {
        if (path_within(p, roots[i])) return 1;
    }

    /* The roots themselves are catastrophic, but normal subdirectories of
       these trees (for example /var/tmp or /home/alice/project) are not. */
    static const char *exact_roots[] = {
        "/var", "/home", "/root", "/srv", "/opt", "/mnt", "/media",
        NULL
    };
    for (int i = 0; exact_roots[i]; i++) {
        if (strcmp(p, exact_roots[i]) == 0 ||
            (strncmp(p, exact_roots[i], strlen(exact_roots[i])) == 0 &&
             p[strlen(exact_roots[i])] == '/' &&
             p[strlen(exact_roots[i]) + 1] == '*'))
            return 1;
    }
    return 0;
}

static int token_is(const char *tok, const char *word) {
    return strcmp(base_name(tok), word) == 0;
}

static int starts_with(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

/* rm with recursive flags against a dangerous target. */
static int dangerous_rm(TokenList *t) {
    for (int i = 0; i < t->count; i++) {
        if (!token_is(t->items[i], "rm")) continue;

        int recursive = 0;
        int no_preserve = 0;
        for (int j = i + 1; j < t->count; j++) {
            const char *tok = t->items[j];
            if (is_operator_token(tok) || is_operator2(tok)) break;

            if (tok[0] == '-' && tok[1] != '\0') {
                if (strcmp(tok, "--recursive") == 0)
                    recursive = 1;
                else if (strcmp(tok, "--no-preserve-root") == 0)
                    no_preserve = 1;
                else if (tok[1] != '-') {
                    for (const char *c = tok + 1; *c; c++) {
                        if (*c == 'r' || *c == 'R') recursive = 1;
                    }
                }
                continue;
            }

            if (no_preserve || recursive) {
                if (path_is_dangerous(tok)) return 1;
            }
        }
    }
    return 0;
}

static int dangerous_chmod(TokenList *t) {
    for (int i = 0; i < t->count; i++) {
        const char *cmd = base_name(t->items[i]);
        int is_chmod = strcmp(cmd, "chmod") == 0;
        int is_chown = strcmp(cmd, "chown") == 0 ||
                       strcmp(cmd, "chgrp") == 0;
        if (!is_chmod && !is_chown) continue;

        int recursive = 0;
        int broad_mode = 0;
        for (int j = i + 1; j < t->count; j++) {
            const char *tok = t->items[j];
            if (is_operator_token(tok) || is_operator2(tok)) break;
            if (tok[0] == '-') {
                if (strcmp(tok, "--recursive") == 0)
                    recursive = 1;
                else if (tok[1] != '-') {
                    for (const char *c = tok + 1; *c; c++)
                        if (*c == 'R') recursive = 1;
                }
                continue;
            }
            if (is_chmod && (strstr(tok, "777") || strstr(tok, "a+rwx")))
                broad_mode = 1;
            if (path_is_dangerous(tok) &&
                (recursive || broad_mode || strcmp(tok, "/") == 0))
                return 1;
        }
    }
    return 0;
}

static int dangerous_find(TokenList *t) {
    for (int i = 0; i < t->count; i++) {
        if (!token_is(t->items[i], "find")) continue;
        int deletes = 0;
        int dangerous_root = 0;
        for (int j = i + 1; j < t->count; j++) {
            const char *tok = t->items[j];
            if (is_operator_token(tok) || is_operator2(tok)) break;
            if (strcmp(tok, "-delete") == 0) deletes = 1;
            if (strcmp(tok, "-exec") == 0) {
                if (j + 1 < t->count &&
                    token_is(t->items[j + 1], "rm"))
                    deletes = 1;
            }
            if (tok[0] != '-' && path_is_dangerous(tok))
                dangerous_root = 1;
        }
        if (deletes && dangerous_root) return 1;
    }
    return 0;
}

static int dangerous_device_tool(TokenList *t) {
    for (int i = 0; i < t->count; i++) {
        const char *cmd = base_name(t->items[i]);
        int wipe = starts_with(cmd, "mkfs") ||
                   strcmp(cmd, "wipefs") == 0 ||
                   strcmp(cmd, "mkswap") == 0 ||
                   strcmp(cmd, "sgdisk") == 0 ||
                   strcmp(cmd, "sfdisk") == 0 ||
                   strcmp(cmd, "gdisk") == 0 ||
                   strcmp(cmd, "cfdisk") == 0 ||
                   strcmp(cmd, "fdisk") == 0 ||
                   strcmp(cmd, "parted") == 0;
        if (!wipe) continue;

        if (starts_with(cmd, "mkfs") || strcmp(cmd, "wipefs") == 0 ||
            strcmp(cmd, "mkswap") == 0)
            return 1;

        for (int j = i + 1; j < t->count; j++) {
            const char *tok = t->items[j];
            if (is_operator_token(tok) || is_operator2(tok)) break;
            if (strstr(tok, "/dev/")) return 1;
        }
    }
    return 0;
}

static int dangerous_dd(TokenList *t) {
    for (int i = 0; i < t->count; i++) {
        if (!token_is(t->items[i], "dd")) continue;
        for (int j = i + 1; j < t->count; j++) {
            const char *tok = t->items[j];
            if (is_operator_token(tok) || is_operator2(tok)) break;
            if (strncmp(tok, "of=", 3) == 0 &&
                strstr(tok, "/dev/"))
                return 1;
        }
    }
    return 0;
}

static int dangerous_process_commands(TokenList *t) {
    for (int i = 0; i < t->count; i++) {
        const char *cmd = base_name(t->items[i]);
        if (strcmp(cmd, "shutdown") == 0 ||
            strcmp(cmd, "reboot") == 0 ||
            strcmp(cmd, "halt") == 0 ||
            strcmp(cmd, "poweroff") == 0 ||
            strcmp(cmd, "kexec") == 0 ||
            strcmp(cmd, "killall5") == 0)
            return 1;
        if (strcmp(cmd, "init") == 0 && i + 1 < t->count) {
            const char *arg = t->items[i + 1];
            if (strcmp(arg, "0") == 0 || strcmp(arg, "6") == 0)
                return 1;
        }
        if (strcmp(cmd, "kill") == 0) {
            for (int j = i + 1; j < t->count; j++) {
                const char *tok = t->items[j];
                if (is_operator_token(tok) || is_operator2(tok)) break;
                if (strcmp(tok, "-1") == 0) return 1;
            }
        }
    }
    return 0;
}

static int dangerous_redirects(const char *lower) {
    static const char *patterns[] = {
        ">/dev/sd", "> /dev/sd",
        ">/dev/nvme", "> /dev/nvme",
        ">/dev/mmcblk", "> /dev/mmcblk",
        ">/dev/disk", "> /dev/disk",
        "of=/dev/sd", "of=/dev/nvme", "of=/dev/mmcblk",
        "tee /dev/sd", "tee /dev/nvme", "tee /dev/mmcblk",
        "sysrq-trigger",
        "/dev/tcp/",
        ":(){",
        ":() {",
        NULL
    };
    for (int i = 0; patterns[i]; i++) {
        if (strstr(lower, patterns[i])) return 1;
    }
    return 0;
}

static int pipe_to_shell(const char *lower) {
    for (const char *p = lower; *p; p++) {
        if (*p != '|') continue;
        if (p[1] == '|') { p++; continue; }
        const char *q = p + 1;
        while (*q == ' ' || *q == '\t') q++;
        if (strncmp(q, "sudo ", 5) == 0) {
            q += 5;
            while (*q == ' ' || *q == '\t') q++;
        }
        if (strncmp(q, "/bin/", 5) == 0) q += 5;
        else if (strncmp(q, "/usr/bin/", 9) == 0) q += 9;
        static const char *shells[] = {
            "sh", "bash", "zsh", "dash", "ksh", "fish", "csh", "tcsh", NULL
        };
        for (int i = 0; shells[i]; i++) {
            size_t n = strlen(shells[i]);
            if (strncmp(q, shells[i], n) == 0 &&
                !(isalnum((unsigned char)q[n]) || q[n] == '_'))
                return 1;
        }
    }
    return 0;
}

static int dangerous_reverse_shell(const char *lower, TokenList *t) {
    if (strstr(lower, "socat") && strstr(lower, "exec:"))
        return 1;
    for (int i = 0; i < t->count; i++) {
        const char *cmd = base_name(t->items[i]);
        if (strcmp(cmd, "nc") == 0 || strcmp(cmd, "ncat") == 0 ||
            strcmp(cmd, "netcat") == 0) {
            for (int j = i + 1; j < t->count; j++) {
                const char *tok = t->items[j];
                if (is_operator_token(tok) || is_operator2(tok)) break;
                if (strcmp(tok, "-e") == 0 || strcmp(tok, "-c") == 0)
                    return 1;
            }
        }
        if (strcmp(cmd, "bash") == 0 || strcmp(cmd, "sh") == 0) {
            for (int j = i + 1; j < t->count; j++) {
                const char *tok = t->items[j];
                if (is_operator_token(tok) || is_operator2(tok)) break;
                if (strcmp(tok, "-i") == 0) return 1;
            }
        }
    }
    return 0;
}

static int dangerous_download_exec(const char *lower, TokenList *t) {
    int has_fetch = strstr(lower, "curl") || strstr(lower, "wget");
    if (has_fetch && pipe_to_shell(lower)) return 1;
    if (!has_fetch) return 0;

    for (int i = 0; i < t->count; i++) {
        const char *cmd = base_name(t->items[i]);
        if (strcmp(cmd, "eval") == 0 || strcmp(cmd, "source") == 0 ||
            strcmp(cmd, ".") == 0)
            return 1;
    }
    return 0;
}

int safety_check(const char *cmd) {
    if (!cmd || !*cmd) return 0;

    char *lower = strdup(cmd);
    if (!lower) return 0;
    for (char *p = lower; *p; p++)
        *p = (char)tolower((unsigned char)*p);

    int safe = 1;
    TokenList tokens;
    tokenize(lower, &tokens);

    if (dangerous_redirects(lower) ||
        dangerous_rm(&tokens) ||
        dangerous_chmod(&tokens) ||
        dangerous_find(&tokens) ||
        dangerous_device_tool(&tokens) ||
        dangerous_dd(&tokens) ||
        dangerous_process_commands(&tokens) ||
        dangerous_reverse_shell(lower, &tokens) ||
        dangerous_download_exec(lower, &tokens) ||
        pipe_to_shell(lower))
        safe = 0;

    tokens_free(&tokens);
    free(lower);
    return safe;
}
