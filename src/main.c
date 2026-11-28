#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <ncurses.h>
#include "ui.h"
#include "gemini.h"
#include "parser.h"
#include "config.h"

int main(void) {
    setlocale(LC_ALL, "");

    char api_key[256];
    char model[64];
    
    config_get_api_key(api_key, sizeof(api_key));
    config_get_model(model, sizeof(model));

    ui_init();
    ui_loop(api_key, model);
    ui_cleanup();
    return 0;
}
