#include <locale.h>
#include <stdlib.h>
#include <curl/curl.h>

#include "config.h"
#include "ui.h"

int main(void) {
    setlocale(LC_ALL, "");
    curl_global_init(CURL_GLOBAL_DEFAULT);

    config_init();
    ui_init();
    ui_loop();
    ui_cleanup();
    config_shutdown();

    curl_global_cleanup();
    return 0;
}
