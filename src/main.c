#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <ncurses.h>
#include "ui.h"
#include "gemini.h"
#include "parser.h"

int main(void) {
    setlocale(LC_ALL, "");

    const char *api_key = getenv("GEMINI_API_KEY");
    if (!api_key) {
        fprintf(stderr, "GEMINI_API_KEY nicht gesetzt\n");
        return 1;
    }

    ui_init();
    ui_loop(api_key);
    ui_cleanup();
    return 0;
}
