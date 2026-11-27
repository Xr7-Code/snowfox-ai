#include <locale.h>
#include <ncurses.h>
#include "ui.h"
#include "gemini.h"
#include "parser.h"

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
    // API-Key aus Umgebungsvariable lesen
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
