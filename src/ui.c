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

// Helper for the API key popup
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
    
    // Manually read characters so Enter is always caught correctly
    while (1) {
        ch = wgetch(popup);
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            break;
        } else if (ch == 27) { // ESC key
            idx = 0; // Treat as cancel
            break;
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (idx > 0) {
                idx--;
                key[idx] = '\0';
                mvwprintw(popup, 3, 4, "%s ", key); // Clear char
                wmove(popup, 3, 4 + idx);
            }
        } else if (ch >= 32 && ch < 127 && idx < (int)sizeof(key) - 1) {
            key[idx++] = (char)ch;
            key[idx] = '\0';
            mvwprintw(popup, 3, 4, "%s", key);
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
    touchwin(stdscr);
    wrefresh(stdscr);
}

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

    mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
    mouseinterval(0);

    int h, w;
    getmaxyx(stdscr, h, w);
    
    chat_win  = newwin(h - 4, w, 0, 0);
    input_win = newwin(3, w, h - 4, 0);
    status_win = newwin(1, w, h - 1, 0);

    scrollok(chat_win, TRUE);
    keypad(input_win, TRUE);
    wtimeout(input_win, 50); // Non-blocking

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

void ui_loop(const char *initial_api_key) {
    strncpy(api_key_buf, initial_api_key, sizeof(api_key_buf) - 1);
    api_key_buf[sizeof(api_key_buf) - 1] = '\0';
    
    char input[1024] = {0};
    int idx = 0;
    
    wprintw(chat_win, "Welcome to SnowFox AI. Type /providers to set an API key.\n\n");
    wrefresh(chat_win);

    while (1) {
        werase(input_win);
        box(input_win, 0, 0);
        mvwprintw(input_win, 1, 2, "> %s", input);
        wrefresh(input_win);
        wmove(input_win, 1, 4 + idx);
        wrefresh(input_win);

        int ch = wgetch(input_win);
        if (ch == ERR) continue;

        if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) == OK) {
                if (wenclose(input_win, ev.y, ev.x)) {
                    /* Focus remains here */
                }
            }
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            if (idx == 0) continue;
            input[idx] = '\0';
            
            // Check for /providers command FIRST, before printing it to chat
            if (strcmp(input, "/providers") == 0 || strcmp(input, "/api") == 0) {
                idx = 0; 
                input[0] = '\0';
                werase(input_win);
                wrefresh(input_win);
                prompt_api_key();
                // Force a redraw of the input box after the popup closes
                touchwin(input_win);
                wrefresh(input_win);
                continue;
            }

            // Print user message
            wprintw(chat_win, "You: %s\n", input);
            wrefresh(chat_win);

            // Regular message
            ui_set_status("Waiting for Gemini...");
            wprintw(chat_win, "AI: ");
            wrefresh(chat_win);
            
            gemini_stream_chat(api_key_buf, input, ui_append_chat);
            
            wprintw(chat_win, "\n\n");
            wrefresh(chat_win);
            ui_set_status("Ready");
            
            // Clear input AFTER processing the message
            idx = 0; 
            input[0] = '\0';
            werase(input_win);
            wrefresh(input_win);
            
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (idx > 0) input[--idx] = '\0';
        } else if (ch >= 32 && ch < 127 && idx < (int)sizeof(input) - 1) {
            input[idx++] = (char)ch;
        }
    }
}

void ui_cleanup(void) {
    endwin();
}
