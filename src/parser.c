// parser.c
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "parser.h"

ParsedCommand parse_ai_response(const char *text) {
    ParsedCommand cmd = {CMD_NONE, NULL, NULL};

    // Muster: run 'CMD' oder run CMD (bis Zeilenende)
    const char *p = strstr(text, "run '");
    if (p) {
        p += 5;
        const char *end = strchr(p, '\'');
        if (end) {
            cmd.type = CMD_RUN;
            cmd.arg = strndup(p, end - p);
        }
        return cmd;
    }
    // run ohne Quotes: "run ls -la" → alles nach "run " ist der Befehl
    p = strstr(text, "run ");
    if (p) {
        p += 4;
        while (*p == ' ') p++;
        if (*p && *p != '\'' && *p != '\n') {
            cmd.type = CMD_RUN;
            cmd.arg = strdup(p);
        }
        return cmd;
    }

    // Muster: create-canvas mode:TYPE 'INHALT' oder ohne Quotes
    p = strstr(text, "create-canvas mode:");
    if (p) {
        p += 19; // nach "mode:"
        const char *mode_end = strchr(p, ' ');
        if (mode_end) {
            cmd.type = CMD_CANVAS;
            cmd.mode = strndup(p, mode_end - p);
            // Inhalt: mit oder ohne Anführungszeichen
            const char *content_start = mode_end + 1;
            while (*content_start == ' ') content_start++;
            if (*content_start == '\'') {
                // mit Quotes: bis zum schliessenden '
                content_start++;
                const char *end = strchr(content_start, '\'');
                if (end)
                    cmd.arg = strndup(content_start, end - content_start);
                else
                    cmd.arg = strdup(content_start); // kein schliessender Quote → Rest nehmen
            } else {
                // ohne Quotes: alles bis Zeilenende
                cmd.arg = strdup(content_start);
            }
        }
    }
    return cmd;
}

void parsed_command_free(ParsedCommand *cmd) {
    free(cmd->mode);
    free(cmd->arg);
}
