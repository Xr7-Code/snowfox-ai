#include <ncurses.h>
#include <string.h>
#include <stdlib.h>
#include "ui.h"
#include "parser.h"
#include "gemini.h"
#include "safety.h"
#include "config.h"

static WINDOW *chat_win, *input_win, *status_win;
static char api_key_buf[256];
static char model_buf[64];

static void prompt_api_key(void) {
    int h = 7, w = 60;
    int y = (LINES - h) / 2;
    int x = (COLS - w) / 2;
    WINDOW *popup = newwin(h, w, y, x);
    box(popup, 0, 0);
    keypad(popup, TRUE);
    
    mvwprintw(popup, 1, 2, "Enter Gemini API Key (or 'q' to cancel):");
    mvwprintw(popup, 3, 2, "> ");
    wrefresh(popup);
    
    char key[256] = {0};
    int idx = 0;
    int ch;
    
    while (1) {
        ch = wgetch(popup);
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) break;
        else if (ch == 27) { idx = 0; break; }
        else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (idx > 0) {
                idx--;
                key[idx] = '\0';
                // Komplette Zeile neu zeichnen, um Geisterzeichen zu vermeiden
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
    
    if (idx > 0 && strcmp(key, "q") != 0) {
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
    int count = gemini_list_models(api_key_buf, models, 32);
    
    if (count == 0) {
        ui_set_status("No models found (check API key).");
        return;
    }
    
    int h = count + 4, w = 60;
    if (h > LINES - 4) h = LINES - 4;
    int y = (LINES - h) / 2;
    int x = (COLS - w) / 2;
    WINDOW *popup = newwin(h, w, y, x);
    box(popup, 0, 0);
    keypad(popup, TRUE);
    
    mvwprintw(popup, 1, 2, "Select a model (Up/Down, Enter):");
    
    int highlight = 0;
    int ch;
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

void ui_init(void) {
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    
    curs_set(1); // Cursor sichtbar machen!
    
    start_color();
    use_default_colors();
    init_pair(1, COLOR_CYAN, -1);
    init_pair(2, COLOR_YELLOW, -1);
    init_pair(3, COLOR_GREEN, -1);

    mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
    mouseinterval(0);

    int h, w;
    getmaxyx(stdscr, h, w);
    
    chat_win  = newwin(h - 4, w, 0, 0);
    input_win = newwin(3, w, h - 4, 0);
    status_win = newwin(1, w, h - 1, 0);

    scrollok(chat_win, TRUE);
    keypad(input_win, TRUE);
    wtimeout(input_win, 50);

    wbkgd(status_win, COLOR_PAIR(1));
    mvwprintw(status_win, 0, 0, " SnowFox AI - Ready ");
    wrefresh(status_win);
    wrefresh(chat_win);
}

void ui_append_chat(const char *text) {
    wprintw(chat_win, "%s", text);
    wrefresh(chat_win);
}

void ui_set_status(const char *msg) {
    werase(status_win);
    mvwprintw(status_win, 0, 0, " %s", msg);
    wrefresh(status_win);
}

void ui_loop(const char *initial_api_key, const char *initial_model) {
    strncpy(api_key_buf, initial_api_key, sizeof(api_key_buf) - 1);
    api_key_buf[sizeof(api_key_buf) - 1] = '\0';
    strncpy(model_buf, initial_model, sizeof(model_buf) - 1);
    model_buf[sizeof(model_buf) - 1] = '\0';
    
    char input[1024] = {0};
    int idx = 0;
    
    wprintw(chat_win, "Welcome to SnowFox AI.\n");
    wprintw(chat_win, "Type /providers for API key, /models to select model.\n\n");
    wrefresh(chat_win);

    while (1) {
        // wclear löscht das Fenster komplett, clearok erzwingt physisches Neuzeichnen
        wclear(input_win);
        box(input_win, 0, 0);
        mvwprintw(input_win, 1, 2, "> %s", input);
        wmove(input_win, 1, 4 + idx); // Cursor an die richtige Stelle
        clearok(input_win, TRUE);
        wrefresh(input_win);

        int ch = wgetch(input_win);
        if (ch == ERR) continue;

        if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) == OK && wenclose(input_win, ev.y, ev.x)) {
                // Fokus bleibt
            }
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            if (idx == 0) continue;
            input[idx] = '\0';
            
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

            wprintw(chat_win, "You: %s\n", input);
            wrefresh(chat_win);

            ui_set_status("Waiting for Gemini...");
            wprintw(chat_win, "AI: ");
            wrefresh(chat_win);
            
            gemini_stream_chat(api_key_buf, model_buf, input, ui_append_chat);
            
            wprintw(chat_win, "\n\n");
            wrefresh(chat_win);
            ui_set_status("Ready");
            
            idx = 0; input[0] = '\0';
            
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (idx > 0) {
                input[--idx] = '\0';
            }
        } else if (ch >= 32 && ch < 127 && idx < (int)sizeof(input) - 1) {
            input[idx++] = (char)ch;
            input[idx] = '\0'; // Wichtig für saubere Anzeige
        }
    }
}

void ui_cleanup(void) {
    endwin();
}
