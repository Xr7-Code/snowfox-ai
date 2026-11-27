#include <ncurses.h>
#include <string.h>
#include <stdlib.h>
#include "ui.h"
#include "parser.h"
#include "gemini.h"

static WINDOW *chat_win, *input_win, *status_win;

void ui_init(void) {
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    start_color();
    use_default_colors();
    init_pair(1, COLOR_CYAN, -1);
    init_pair(2, COLOR_YELLOW, -1);
    init_pair(3, COLOR_GREEN, -1);

    // Maus aktivieren – ALL_MOUSE_EVENTS enthält Bewegungen NICHT,
    // REPORT_MOUSE_POSITION ist separat nötig [citation:1][citation:2]
    mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
    mouseinterval(0);

    int h, w;
    getmaxyx(stdscr, h, w);
    chat_win  = newwin(h - 3, w, 0, 0);
    input_win = newwin(2, w, h - 3, 0);
    status_win = newwin(1, w, h - 1, 0);

    scrollok(chat_win, TRUE);
    keypad(input_win, TRUE);
    wtimeout(input_win, 50); // nicht-blockierend für Streaming

    wbkgd(status_win, COLOR_PAIR(1));
    mvwprintw(status_win, 0, 0, " SnowFox AI – bereit ");
    wrefresh(status_win);
    wrefresh(chat_win);
}

void ui_append_chat(const char *text) {
    wprintw(chat_win, "%s\n", text);
    wrefresh(chat_win);
}

void ui_set_status(const char *msg) {
    werase(status_win);
    mvwprintw(status_win, 0, 0, " %s", msg);
    wrefresh(status_win);
}

void ui_loop(const char *api_key) {
    char input[1024] = {0};
    int idx = 0;
    wprintw(chat_win, "Bereit. Tippe eine Nachricht und drücke Enter.\n\n");
    wrefresh(chat_win);

    while (1) {
        werase(input_win);
        box(input_win, 0, 0);
        mvwprintw(input_win, 1, 2, "> %s", input);
        wrefresh(input_win);
        wmove(input_win, 1, 4 + idx);

        int ch = wgetch(input_win);
        if (ch == ERR) continue;

        if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) == OK) {
                // Klick auf Eingabezeile fokussiert sie
                if (wenclose(input_win, ev.y, ev.x)) {
                    // Cursor in Eingabezeile – nichts weiter nötig
                }
                // Klick auf Chat-Bereich: Scroll-Logik könnte hier kommen
            }
        } else if (ch == '\n' || ch == KEY_ENTER) {
            if (idx == 0) continue;
            input[idx] = '\0';
            ui_append_chat(input);

            // Parser prüfen: KI-Befehl oder normale Nachricht?
            ParsedCommand cmd = parse_ai_response(input);
            if (cmd.type == CMD_RUN) {
                if (safety_check(cmd.arg)) {
                    ui_set_status("Führe Befehl aus…");
                    // system() – später durch popen mit Ausgabe-Capture ersetzen
                    system(cmd.arg);
                } else {
                    ui_append_chat("[BLOCKIERT] Befehl aus Sicherheitsgründen abgelehnt.");
                }
            } else {
                // Normale Chat-Nachricht → an Gemini senden (Streaming)
                ui_set_status("Warte auf Gemini…");
                gemini_stream_chat(api_key, input, ui_append_chat);
                ui_set_status("Bereit");
            }
            idx = 0; input[0] = '\0';
        } else if (ch == KEY_BACKSPACE || ch == 127) {
            if (idx > 0) input[--idx] = '\0';
        } else if (ch >= 32 && ch < 127 && idx < (int)sizeof(input) - 1) {
            input[idx++] = (char)ch;
        }
    }
}

void ui_cleanup(void) {
    endwin();
}
