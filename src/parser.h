// parser.h
#ifndef PARSER_H
#define PARSER_H
typedef enum { CMD_NONE, CMD_RUN, CMD_CANVAS } CommandType;
typedef struct {
    CommandType type;
    char *mode;   // für canvas: "code" etc.
    char *arg;    // Befehl oder Canvas-Inhalt
} ParsedCommand;

ParsedCommand parse_ai_response(const char *text);
void parsed_command_free(ParsedCommand *cmd);
#endif
