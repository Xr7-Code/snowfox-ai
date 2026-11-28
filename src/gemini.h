#ifndef GEMINI_H
#define GEMINI_H

#include <stddef.h>

typedef void (*chunk_cb)(const char *text);

typedef struct {
    char *role;    /* "user" or "model" */
    char *content;
} GeminiMessage;

typedef struct {
    GeminiMessage *messages;
    int count;
    int capacity;
} GeminiContext;

void gemini_context_init(GeminiContext *ctx);
void gemini_context_add(GeminiContext *ctx, const char *role, const char *content);
void gemini_context_free(GeminiContext *ctx);

/* prompt is added to ctx as "user" before sending; AI reply is stored as "model" */
int gemini_stream_chat(const char *api_key, const char *model,
                       GeminiContext *ctx, const char *prompt,
                       chunk_cb on_chunk);

/* err_buf receives a human-readable error/notice; pass NULL to ignore */
int gemini_list_models(const char *api_key, char models[][64], int max_models,
                       char *err_buf, size_t err_buf_len);

#endif
