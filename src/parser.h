#ifndef PARSER_H
#define PARSER_H

#include <stddef.h>

typedef struct {
    char *path;
    char *content;
    char *language;
} ParsedFile;

typedef struct {
    ParsedFile *files;
    int file_count;
    char **commands;
    int command_count;
} ParsedActions;

/*
 * Parses a fenced-code info string such as:
 *   c filename=src/main.c
 *   python file="scripts/tool.py"
 *   c:src/main.c
 * Extracts the language and the optional target path.
 */
void parse_fence_info(const char *info, char *language, size_t langsz,
                      char *path, size_t pathsz);

void parsed_actions_init(ParsedActions *a);
void parsed_actions_free(ParsedActions *a);

/*
 * Scans an AI answer for:
 *   - fenced code blocks with a filename / path
 *   - fenced blocks tagged run/cmd/shell-run (executed after confirmation)
 *   - legacy  run '...'  and  create-canvas mode:c '...'  lines
 */
void parse_ai_actions(const char *text, ParsedActions *out);

#endif
