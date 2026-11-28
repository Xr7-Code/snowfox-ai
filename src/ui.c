#include <ncurses.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include "ui.h"
#include "parser.h"
#include "gemini.h"
#include "safety.h"
#include "config.h"

static WINDOW *chat_win, *input_win, *status_win;
static char api_key_buf[256];
static char model_buf[64];
static GeminiContext g_ctx;

/* ── helpers ────────────────────────────────────────────────────────────── */

void ui_append_chat(const char *text) {
    wprintw(chat_win, "%s", text);
    wrefresh(chat_win);
}

void ui_set_status(const char *msg) {
    werase(status_win);
    mvwprintw(status_win, 0, 0, " %s", msg);
    wrefresh(status_win);
}

static void redraw_input(const char *input, int idx) {
    wclear(input_win);
    box(input_win, 0, 0);
    mvwprintw(input_win, 1, 2, "> %s", input);
    wmove(input_win, 1, 4 + idx);
    clearok(input_win, TRUE);
    wrefresh(input_win);
}

/* ── confirmation popup (y/N) ───────────────────────────────────────────── */
/* Returns 1 if user pressed y/Y, 0 otherwise */
static int confirm_popup(const char *title, const char *line1, const char *line2) {
    int h = 7, w = 70;
    if (w > COLS - 2) w = COLS - 2;
    int y = (LINES - h) / 2;
    int x = (COLS - w) / 2;
    WINDOW *pop = newwin(h, w, y, x);
    box(pop, 0, 0);
    mvwprintw(pop, 1, 2, "%s", title);
    if (line1) mvwprintw(pop, 2, 2, "%.65s", line1);
    if (line2) mvwprintw(pop, 3, 2, "%.65s", line2);
    mvwprintw(pop, 5, 2, "Execute? [y/N]: ");
    wrefresh(pop);
    int ch = wgetch(pop);
    delwin(pop);
    clearok(curscr, TRUE);
    wrefresh(stdscr);
    touchwin(chat_win); wrefresh(chat_win);
    touchwin(input_win); wrefresh(input_win);
    touchwin(status_win); wrefresh(status_win);
    return (ch == 'y' || ch == 'Y');
}

/* ── execute a shell command, show output, then send result to AI ───────── */
static void exec_and_followup(const char *cmd) {
    /* safety check */
    if (!safety_check(cmd)) {
        wprintw(chat_win, "[Safety] Command blocked: %s\n\n", cmd);
        wrefresh(chat_win);
        return;
    }

    /* confirmation */
    char title[128];
    snprintf(title, sizeof(title), "AI wants to run a command:");
    if (!confirm_popup(title, cmd, NULL)) {
        wprintw(chat_win, "[Cancelled by user]\n\n");
        wrefresh(chat_win);
        return;
    }

    wprintw(chat_win, "\n$ %s\n", cmd);
    wrefresh(chat_win);

    /* run */
    char combined_cmd[2048];
    snprintf(combined_cmd, sizeof(combined_cmd), "(%s) 2>&1", cmd);
    FILE *fp = popen(combined_cmd, "r");
    if (!fp) {
        wprintw(chat_win, "[Error: could not execute command]\n\n");
        wrefresh(chat_win);
        return;
    }

    /* collect output, strip ANSI escape sequences */
    char out_buf[8192] = {0};
    size_t out_len = 0;
    char line[512];
    while (fgets(line, sizeof(line), fp) && out_len < sizeof(out_buf) - 1) {
        /* strip ANSI escapes: ESC [ ... m/J/H/etc */
        char clean[512];
        size_t ci = 0;
        for (size_t li = 0; line[li] && ci < sizeof(clean) - 1; li++) {
            if ((unsigned char)line[li] == 0x1b && line[li+1] == '[') {
                li += 2; /* skip ESC [ */
                while (line[li] && !((line[li] >= 'A' && line[li] <= 'Z') ||
                                     (line[li] >= 'a' && line[li] <= 'z')))
                    li++; /* skip params */
                /* li now points at the final letter — the for loop will li++ past it */
            } else {
                clean[ci++] = line[li];
            }
        }
        clean[ci] = '\0';
        if (ci > 0) {
            wprintw(chat_win, "%s", clean);
            wrefresh(chat_win);
            if (out_len + ci < sizeof(out_buf) - 1) {
                memcpy(out_buf + out_len, clean, ci);
                out_len += ci;
            }
        }
    }
    out_buf[out_len] = '\0';
    pclose(fp);

    wprintw(chat_win, "\n");
    wrefresh(chat_win);

    /* send output back to AI */
    char followup[8512];
    snprintf(followup, sizeof(followup),
             "Command executed: %s\nOutput:\n%s", cmd, out_buf);

    ui_set_status("Sending result to AI...");
    wprintw(chat_win, "AI: ");
    wrefresh(chat_win);

    gemini_stream_chat(api_key_buf, model_buf, &g_ctx, followup, ui_append_chat);

    wprintw(chat_win, "\n\n");
    wrefresh(chat_win);
    ui_set_status("Ready");
}

/* ── create-canvas: write content to ~/snowfox_<n>.<ext> ────────────────── */
static void handle_canvas(const char *mode, const char *content) {
    /* pick extension from mode */
    const char *ext = "txt";
    if (mode) {
        if (strcmp(mode, "code") == 0 || strcmp(mode, "c") == 0) ext = "c";
        else if (strcmp(mode, "python") == 0 || strcmp(mode, "py") == 0) ext = "py";
        else if (strcmp(mode, "sh") == 0 || strcmp(mode, "bash") == 0) ext = "sh";
        else if (strcmp(mode, "html") == 0) ext = "html";
        else if (strcmp(mode, "json") == 0) ext = "json";
        else if (strcmp(mode, "md") == 0 || strcmp(mode, "markdown") == 0) ext = "md";
    }

    const char *home = getenv("HOME");
    char path[512];
    if (home)
        snprintf(path, sizeof(path), "%s/snowfox_canvas_%ld.%s", home, (long)time(NULL), ext);
    else
        snprintf(path, sizeof(path), "/tmp/snowfox_canvas_%ld.%s", (long)time(NULL), ext);

    FILE *f = fopen(path, "w");
    if (f) {
        fputs(content, f);
        fclose(f);
        wprintw(chat_win, "\n[Canvas created: %s]\n\n", path);
    } else {
        wprintw(chat_win, "\n[Canvas: could not create file at %s]\n\n", path);
    }
    wrefresh(chat_win);
}

/* ── process a full AI response for embedded commands ───────────────────── */
static void process_ai_response(const char *full_response) {
    /* scan line by line for commands */
    char *copy = strdup(full_response);
    char *line = copy;
    char *nl;
    while (line && *line) {
        nl = strchr(line, '\n');
        if (nl) *nl = '\0';

        ParsedCommand cmd = parse_ai_response(line);
        if (cmd.type == CMD_RUN && cmd.arg) {
            exec_and_followup(cmd.arg);
        } else if (cmd.type == CMD_CANVAS && cmd.arg) {
            handle_canvas(cmd.mode ? cmd.mode : "code", cmd.arg);
        }
        parsed_command_free(&cmd);

        line = nl ? nl + 1 : NULL;
    }
    free(copy);
}

/* ── streaming chat wrapper that also captures full response ────────────── */
typedef struct {
    char *buf;
    size_t len;
} CaptureBuf;

static CaptureBuf g_capture;

static void capturing_cb(const char *text) {
    ui_append_chat(text);
    size_t tlen = strlen(text);
    g_capture.buf = realloc(g_capture.buf, g_capture.len + tlen + 1);
    memcpy(g_capture.buf + g_capture.len, text, tlen);
    g_capture.len += tlen;
    g_capture.buf[g_capture.len] = '\0';
}

/* ── popups ─────────────────────────────────────────────────────────────── */

static void prompt_api_key(void) {
    int h = 7, w = 60;
    int y = (LINES - h) / 2;
    int x = (COLS - w) / 2;
    WINDOW *popup = newwin(h, w, y, x);
    box(popup, 0, 0);
    keypad(popup, TRUE);

    mvwprintw(popup, 1, 2, "Enter Gemini API Key (or ESC to cancel):");
    mvwprintw(popup, 3, 2, "> ");
    wrefresh(popup);

    char key[256] = {0};
    int idx = 0, ch;
    while (1) {
        ch = wgetch(popup);
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) break;
        else if (ch == 27) { idx = 0; break; }
        else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (idx > 0) {
                key[--idx] = '\0';
                mvwprintw(popup, 3, 4, "%-50s", key);
                wmove(popup, 3, 4 + idx);
            }
        } else if (ch >= 32 && ch < 127 && idx < (int)sizeof(key) - 1) {
            key[idx++] = (char)ch;
            key[idx] = '\0';
            mvwprintw(popup, 3, 4, "%-50s", key);
            wmove(popup, 3, 4 + idx);
        }
        wrefresh(popup);
    }

    if (idx > 0) {
        config_save_api_key(key);
        snprintf(api_key_buf, sizeof(api_key_buf), "%s", key);
        ui_set_status("API Key saved.");
    } else {
        ui_set_status("Cancelled.");
    }

    delwin(popup);
    clearok(curscr, TRUE);
    wrefresh(stdscr);
}

static void prompt_model_selection(void) {
    char models[32][64];
    char api_err[256] = {0};
    int count = gemini_list_models(api_key_buf, models, 32, api_err, sizeof(api_err));

    if (count == 0) {
        char msg[320];
        snprintf(msg, sizeof(msg), "No models found: %s", api_err[0] ? api_err : "unknown error");
        ui_set_status(msg);
        return;
    }

    int h = count + 4, w = 60;
    if (h > LINES - 4) h = LINES - 4;
    int y = (LINES - h) / 2;
    int x = (COLS - w) / 2;
    WINDOW *popup = newwin(h, w, y, x);
    box(popup, 0, 0);
    keypad(popup, TRUE);
    if (api_err[0])
        mvwprintw(popup, 1, 2, "%.56s", api_err);
    else
        mvwprintw(popup, 1, 2, "Select a model (Up/Down, Enter):");

    int highlight = 0, ch;
    while (1) {
        for (int i = 0; i < count && i < h - 4; i++) {
            if (i == highlight) wattron(popup, A_REVERSE);
            mvwprintw(popup, 3 + i, 2, "%-40s", models[i]);
            if (i == highlight) wattroff(popup, A_REVERSE);
        }
        wrefresh(popup);

        ch = wgetch(popup);
        if (ch == KEY_UP && highlight > 0) highlight--;
        else if (ch == KEY_DOWN && highlight < count - 1) highlight++;
        else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            config_save_model(models[highlight]);
            snprintf(model_buf, sizeof(model_buf), "%s", models[highlight]);
            ui_set_status("Model saved.");
            break;
        } else if (ch == 27) {
            ui_set_status("Cancelled.");
            break;
        }
    }

    delwin(popup);
    clearok(curscr, TRUE);
    wrefresh(stdscr);
}

/* ── ui_init ────────────────────────────────────────────────────────────── */
void ui_init(void) {
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(1);

    start_color();
    use_default_colors();
    init_pair(1, COLOR_CYAN,   -1);
    init_pair(2, COLOR_YELLOW, -1);
    init_pair(3, COLOR_GREEN,  -1);

    mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
    mouseinterval(0);

    int h, w;
    getmaxyx(stdscr, h, w);

    chat_win   = newwin(h - 4, w, 0, 0);
    input_win  = newwin(3,     w, h - 4, 0);
    status_win = newwin(1,     w, h - 1, 0);

    scrollok(chat_win, TRUE);
    keypad(input_win, TRUE);
    wtimeout(input_win, 50);

    wbkgd(status_win, COLOR_PAIR(1));
    mvwprintw(status_win, 0, 0, " SnowFox AI - Ready ");
    wrefresh(status_win);
    wrefresh(chat_win);

    gemini_context_init(&g_ctx);
    g_capture.buf = NULL;
    g_capture.len = 0;
}

/* ── ui_loop ────────────────────────────────────────────────────────────── */
void ui_loop(const char *initial_api_key, const char *initial_model) {
    strncpy(api_key_buf, initial_api_key,  sizeof(api_key_buf) - 1);
    strncpy(model_buf,   initial_model,    sizeof(model_buf)   - 1);
    api_key_buf[sizeof(api_key_buf) - 1] = '\0';
    model_buf[sizeof(model_buf)     - 1] = '\0';

    char input[1024] = {0};
    int idx = 0;

    wprintw(chat_win, "Welcome to SnowFox AI.\n");
    wprintw(chat_win, "Commands: /help  /providers  /models  /clear  /exit\n");
    wprintw(chat_win, "PgUp/PgDn scrolls the chat.\n\n");
    wrefresh(chat_win);

    while (1) {
        redraw_input(input, idx);
        int ch = wgetch(input_win);
        if (ch == ERR) continue;

        /* ── scroll ─────────────────────────────────────────────────── */
        if (ch == KEY_PPAGE) {          /* Page Up */
            wscrl(chat_win, -5);
            wrefresh(chat_win);
            continue;
        }
        if (ch == KEY_NPAGE) {          /* Page Down */
            wscrl(chat_win, 5);
            wrefresh(chat_win);
            continue;
        }
        /* arrow up/down scroll when input is empty */
        if (ch == KEY_UP && idx == 0) {
            wscrl(chat_win, -3);
            wrefresh(chat_win);
            continue;
        }
        if (ch == KEY_DOWN && idx == 0) {
            wscrl(chat_win, 3);
            wrefresh(chat_win);
            continue;
        }

        /* ── mouse ──────────────────────────────────────────────────── */
        if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) == OK) {
                if (ev.bstate & BUTTON4_PRESSED) {
                    wscrl(chat_win, -3); wrefresh(chat_win);
                } else if (ev.bstate & BUTTON5_PRESSED) {
                    wscrl(chat_win, 3);  wrefresh(chat_win);
                }
            }
            continue;
        }

        /* ── submit ─────────────────────────────────────────────────── */
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            if (idx == 0) continue;
            input[idx] = '\0';

            /* ── built-in commands ──────────────────────────────────── */
            if (strcmp(input, "/help") == 0) {
                wprintw(chat_win,
                    "Commands:\n"
                    "  /help       - show this help\n"
                    "  /providers  - set Gemini API key\n"
                    "  /models     - choose Gemini model\n"
                    "  /clear      - clear chat and history\n"
                    "  /exit       - quit SnowFox AI\n"
                    "  PgUp/PgDn  - scroll chat\n\n");
                wrefresh(chat_win);
                idx = 0; input[0] = '\0';
                continue;
            }

            if (strcmp(input, "/providers") == 0 || strcmp(input, "/api") == 0) {
                idx = 0; input[0] = '\0';
                werase(input_win); wrefresh(input_win);
                prompt_api_key();
                continue;
            }

            if (strcmp(input, "/models") == 0) {
                idx = 0; input[0] = '\0';
                werase(input_win); wrefresh(input_win);
                prompt_model_selection();
                continue;
            }

            if (strcmp(input, "/clear") == 0) {
                gemini_context_free(&g_ctx);
                gemini_context_init(&g_ctx);
                werase(chat_win);
                wprintw(chat_win, "Chat cleared.\n\n");
                wrefresh(chat_win);
                idx = 0; input[0] = '\0';
                continue;
            }

            if (strcmp(input, "/exit") == 0 || strcmp(input, "/quit") == 0) {
                break;
            }

            /* ── send to AI ─────────────────────────────────────────── */
            wprintw(chat_win, "You: %s\n", input);
            wrefresh(chat_win);

            ui_set_status("Waiting for Gemini...");
            wprintw(chat_win, "AI: ");
            wrefresh(chat_win);

            /* reset capture buffer */
            free(g_capture.buf);
            g_capture.buf = NULL;
            g_capture.len = 0;

            gemini_stream_chat(api_key_buf, model_buf, &g_ctx, input, capturing_cb);

            wprintw(chat_win, "\n\n");
            wrefresh(chat_win);
            ui_set_status("Ready");

            /* parse AI response for embedded commands */
            if (g_capture.buf && g_capture.len > 0)
                process_ai_response(g_capture.buf);

            idx = 0; input[0] = '\0';

        /* ── backspace ──────────────────────────────────────────────── */
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (idx > 0) input[--idx] = '\0';

        /* ── regular character ──────────────────────────────────────── */
        } else if (ch >= 32 && ch < 127 && idx < (int)sizeof(input) - 1) {
            input[idx++] = (char)ch;
            input[idx] = '\0';
        }
    }
}

/* ── ui_cleanup ─────────────────────────────────────────────────────────── */
void ui_cleanup(void) {
    gemini_context_free(&g_ctx);
    free(g_capture.buf);
    endwin();
}
