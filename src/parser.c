// parser.c
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "parser.h"

ParsedCommand parse_ai_response(const char *text) {
    ParsedCommand cmd = {CMD_NONE, NULL, NULL};

    // Muster: run '...'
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

    // Muster: create-canvas mode:code '...'
    p = strstr(text, "create-canvas mode:");
    if (p) {
        p += 19; // nach "mode:"
        const char *mode_end = strchr(p, ' ');
        if (mode_end) {
            cmd.type = CMD_CANVAS;
            cmd.mode = strndup(p, mode_end - p);
            const char *start = strchr(mode_end, '\'');
            if (start) {
                const char *end = strchr(start + 1, '\'');
                if (end) cmd.arg = strndup(start + 1, end - start - 1);
            }
        }
    }
    return cmd;
}

void parsed_command_free(ParsedCommand *cmd) {
    free(cmd->mode);
    free(cmd->arg);
}
