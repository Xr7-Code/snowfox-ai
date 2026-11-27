// gemini.h
#ifndef GEMINI_H
#define GEMINI_H
#include <stddef.h>
typedef void (*chunk_cb)(const char *text);
int gemini_stream_chat(const char *api_key, const char *prompt, chunk_cb on_chunk);
#endif
