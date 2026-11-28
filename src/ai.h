#ifndef AI_H
#define AI_H

#include <stddef.h>
#include "config.h"

typedef void (*ai_chunk_cb)(const char *text, void *userdata);

typedef struct {
    char *role;    /* "user" or "assistant" */
    char *content;
} AiMessage;

typedef struct {
    AiMessage *messages;
    int count;
    int capacity;
} AiContext;

void ai_context_init(AiContext *ctx);
void ai_context_add(AiContext *ctx, const char *role, const char *content);
void ai_context_free(AiContext *ctx);
void ai_context_clear(AiContext *ctx);

/*
 * Sends one prompt with the full context and streams the answer.
 * The user prompt is added to ctx before the request and rolled back on
 * failure.  On success the answer is stored as an "assistant" message.
 * Returns 0 on success, -1 on failure; *error_out (if set) receives a
 * malloc'ed, human readable error message.
 */
int ai_stream_chat(const ProviderConfig *provider,
                   const char *system_prompt,
                   AiContext *ctx,
                   const char *prompt,
                   ai_chunk_cb on_chunk, void *userdata,
                   char **error_out);

/* Fetches the model list for the provider. Returns count, fills err_buf. */
int ai_list_models(const ProviderConfig *provider,
                   char models[][CFG_MODEL_MAX], int max_models,
                   char *err_buf, size_t err_buf_len);

#endif
