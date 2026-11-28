#include <curl/curl.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "gemini.h"
#include "cJSON.h"

#define SYSTEM_PROMPT \
    "You are SnowFox AI, an agentic terminal assistant. " \
    "IMPORTANT: To execute a shell command, you MUST output EXACTLY this syntax on its own line: run 'command' " \
    "(with single quotes around the command — no backticks, no markdown code blocks, no other format). " \
    "Example: run 'ls -la' or run 'echo hello'. " \
    "To create a file, output on its own line: create-canvas mode:code 'file content here'. " \
    "NEVER output 'run ...' as part of an explanation sentence. " \
    "Only use the run syntax when you actually want to execute a command. " \
    "Always explain what you are about to do before the run line."

/* ── streaming accumulation buffer ─────────────────────────────────────── */
struct StreamBuf {
    char *data;
    size_t len;
    chunk_cb cb;
    /* accumulate the full AI reply for history */
    char *reply;
    size_t reply_len;
    /* accumulate raw bytes for error reporting */
    char *raw;
    size_t raw_len;
};

struct MemoryBuf {
    char *data;
    size_t len;
};

/* ── GeminiContext ──────────────────────────────────────────────────────── */
void gemini_context_init(GeminiContext *ctx) {
    ctx->messages = NULL;
    ctx->count    = 0;
    ctx->capacity = 0;
}

void gemini_context_add(GeminiContext *ctx, const char *role, const char *content) {
    if (ctx->count >= ctx->capacity) {
        int new_cap = ctx->capacity == 0 ? 8 : ctx->capacity * 2;
        ctx->messages = realloc(ctx->messages, new_cap * sizeof(GeminiMessage));
        ctx->capacity = new_cap;
    }
    ctx->messages[ctx->count].role    = strdup(role);
    ctx->messages[ctx->count].content = strdup(content);
    ctx->count++;
}

void gemini_context_free(GeminiContext *ctx) {
    for (int i = 0; i < ctx->count; i++) {
        free(ctx->messages[i].role);
        free(ctx->messages[i].content);
    }
    free(ctx->messages);
    ctx->messages = NULL;
    ctx->count    = 0;
    ctx->capacity = 0;
}

/* ── curl write callbacks ───────────────────────────────────────────────── */
static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    struct StreamBuf *sb = userdata;
    size_t total = size * nmemb;

    /* keep a full raw copy for error reporting */
    sb->raw = realloc(sb->raw, sb->raw_len + total + 1);
    memcpy(sb->raw + sb->raw_len, ptr, total);
    sb->raw_len += total;
    sb->raw[sb->raw_len] = '\0';

    sb->data = realloc(sb->data, sb->len + total + 1);
    memcpy(sb->data + sb->len, ptr, total);
    sb->len += total;
    sb->data[sb->len] = '\0';

    char *line = sb->data;
    char *nl;
    while ((nl = strchr(line, '\n')) != NULL) {
        *nl = '\0';
        if (strncmp(line, "data: ", 6) == 0) {
            cJSON *root = cJSON_Parse(line + 6);
            if (root) {
                cJSON *cands = cJSON_GetObjectItem(root, "candidates");
                if (cands && cJSON_IsArray(cands)) {
                    cJSON *c0      = cJSON_GetArrayItem(cands, 0);
                    cJSON *content = cJSON_GetObjectItem(c0, "content");
                    cJSON *parts   = cJSON_GetObjectItem(content, "parts");
                    if (parts && cJSON_IsArray(parts)) {
                        cJSON *p0   = cJSON_GetArrayItem(parts, 0);
                        cJSON *text = cJSON_GetObjectItem(p0, "text");
                        if (text && text->valuestring) {
                            if (sb->cb) sb->cb(text->valuestring);
                            /* accumulate reply */
                            size_t tlen = strlen(text->valuestring);
                            sb->reply = realloc(sb->reply, sb->reply_len + tlen + 1);
                            memcpy(sb->reply + sb->reply_len, text->valuestring, tlen);
                            sb->reply_len += tlen;
                            sb->reply[sb->reply_len] = '\0';
                        }
                    }
                }
                cJSON_Delete(root);
            }
        }
        line = nl + 1;
    }
    size_t rest = sb->len - (size_t)(line - sb->data);
    memmove(sb->data, line, rest);
    sb->len = rest;
    sb->data[sb->len] = '\0';
    return total;
}

static size_t write_memory_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    struct MemoryBuf *mb = userdata;
    size_t total = size * nmemb;
    mb->data = realloc(mb->data, mb->len + total + 1);
    memcpy(mb->data + mb->len, ptr, total);
    mb->len += total;
    mb->data[mb->len] = '\0';
    return total;
}

/* ── gemini_stream_chat ─────────────────────────────────────────────────── */
int gemini_stream_chat(const char *api_key, const char *model,
                       GeminiContext *ctx, const char *prompt,
                       chunk_cb on_chunk) {
    if (!api_key || strlen(api_key) == 0) {
        on_chunk("\n[Error: No API Key set. Type /providers to set one.]\n");
        return -1;
    }
    if (!model || strlen(model) == 0) {
        on_chunk("\n[Error: No model selected. Type /models to choose one.]\n");
        return -1;
    }

    /* add user turn to context */
    gemini_context_add(ctx, "user", prompt);

    CURL *curl = curl_easy_init();
    if (!curl) return -1;

    char url[512];
    snprintf(url, sizeof(url),
        "https://generativelanguage.googleapis.com/v1beta/models/%s:streamGenerateContent?alt=sse",
        model);

    /* build JSON body with system instruction + full history */
    cJSON *root = cJSON_CreateObject();

    /* system instruction */
    cJSON *sys = cJSON_CreateObject();
    cJSON *sys_parts = cJSON_AddArrayToObject(sys, "parts");
    cJSON *sp0 = cJSON_CreateObject();
    cJSON_AddStringToObject(sp0, "text", SYSTEM_PROMPT);
    cJSON_AddItemToArray(sys_parts, sp0);
    cJSON_AddItemToObject(root, "systemInstruction", sys);

    /* contents: all history messages */
    cJSON *contents = cJSON_AddArrayToObject(root, "contents");
    for (int i = 0; i < ctx->count; i++) {
        cJSON *msg   = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "role", ctx->messages[i].role);
        cJSON *parts = cJSON_AddArrayToObject(msg, "parts");
        cJSON *p0    = cJSON_CreateObject();
        cJSON_AddStringToObject(p0, "text", ctx->messages[i].content);
        cJSON_AddItemToArray(parts, p0);
        cJSON_AddItemToArray(contents, msg);
    }

    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    struct StreamBuf sb = {NULL, 0, on_chunk, NULL, 0, NULL, 0};

    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
    char auth_hdr[512];
    snprintf(auth_hdr, sizeof(auth_hdr), "x-goog-api-key: %s", api_key);
    hdrs = curl_slist_append(hdrs, auth_hdr);

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sb);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    int ok = (res == CURLE_OK && http_code == 200);

    if (!ok) {
        if (res != CURLE_OK) {
            char errmsg[128];
            snprintf(errmsg, sizeof(errmsg), "\n[Network error: %s]\n", curl_easy_strerror(res));
            on_chunk(errmsg);
        } else {
            char errhdr[64];
            snprintf(errhdr, sizeof(errhdr), "\n[API Error HTTP %ld]: ", http_code);
            on_chunk(errhdr);
            /* show first 400 chars of raw response (the actual JSON error message) */
            if (sb.raw && sb.raw_len > 0) {
                char excerpt[401];
                size_t show = sb.raw_len < 400 ? sb.raw_len : 400;
                memcpy(excerpt, sb.raw, show);
                excerpt[show] = '\0';
                on_chunk(excerpt);
            }
            on_chunk("\n");
        }
        /* remove the user turn we just added since request failed */
        free(ctx->messages[ctx->count - 1].role);
        free(ctx->messages[ctx->count - 1].content);
        ctx->count--;
    } else {
        /* store model reply in context */
        if (sb.reply && sb.reply_len > 0)
            gemini_context_add(ctx, "model", sb.reply);
    }

    free(body);
    free(sb.data);
    free(sb.reply);
    free(sb.raw);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return ok ? 0 : -1;
}

/* ── Hardcoded fallback model list (current as of Nov 2026) ─────────────── */
static const char *FALLBACK_MODELS[] = {
    "gemini-3.5-flash-lite",
    "gemini-4-hydrogen",
    "gemini-4-neon",
    "gemini-4-carbon",
    NULL
};

/* ── gemini_list_models ─────────────────────────────────────────────────── */
int gemini_list_models(const char *api_key, char models[][64], int max_models,
                       char *err_buf, size_t err_buf_len) {
    if (err_buf && err_buf_len > 0) err_buf[0] = '\0';

    /* No API key → return hardcoded list so the user can at least pick */
    if (!api_key || strlen(api_key) == 0) {
        int count = 0;
        for (int i = 0; FALLBACK_MODELS[i] && count < max_models; i++) {
            strncpy(models[count], FALLBACK_MODELS[i], 63);
            models[count][63] = '\0';
            count++;
        }
        if (err_buf) snprintf(err_buf, err_buf_len, "No API key — showing built-in list");
        return count;
    }

    CURL *curl = curl_easy_init();
    if (!curl) return 0;

    const char *url = "https://generativelanguage.googleapis.com/v1beta/models";
    struct MemoryBuf mb = {NULL, 0};

    struct curl_slist *hdrs = NULL;
    char auth_hdr[512];
    snprintf(auth_hdr, sizeof(auth_hdr), "x-goog-api-key: %s", api_key);
    hdrs = curl_slist_append(hdrs, auth_hdr);

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_memory_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &mb);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    int count = 0;

    if (res != CURLE_OK) {
        if (err_buf) snprintf(err_buf, err_buf_len, "Network error: %s", curl_easy_strerror(res));
    } else if (http_code != 200) {
        /* API error — surface first 200 chars of body so user sees why */
        if (err_buf && mb.data) {
            snprintf(err_buf, err_buf_len, "API error %ld: %.200s", http_code, mb.data);
        } else if (err_buf) {
            snprintf(err_buf, err_buf_len, "API error HTTP %ld", http_code);
        }
    } else if (mb.data) {
        cJSON *root = cJSON_Parse(mb.data);
        if (root) {
            cJSON *arr = cJSON_GetObjectItem(root, "models");
            if (arr && cJSON_IsArray(arr)) {
                cJSON *item = NULL;
                cJSON_ArrayForEach(item, arr) {
                    cJSON *methods = cJSON_GetObjectItem(item, "supportedGenerationMethods");
                    cJSON *name    = cJSON_GetObjectItem(item, "name");
                    if (methods && cJSON_IsArray(methods) && name && cJSON_IsString(name)) {
                        int supports_gen = 0;
                        cJSON *method = NULL;
                        cJSON_ArrayForEach(method, methods) {
                            if (method->valuestring &&
                                strcmp(method->valuestring, "generateContent") == 0) {
                                supports_gen = 1; break;
                            }
                        }
                        if (supports_gen && count < max_models) {
                            const char *m = strchr(name->valuestring, '/');
                            m = m ? m + 1 : name->valuestring;
                            strncpy(models[count], m, 63);
                            models[count][63] = '\0';
                            count++;
                        }
                    }
                }
            }
            cJSON_Delete(root);
        }
    }

    /* If API returned nothing useful, fall back to built-in list */
    if (count == 0) {
        for (int i = 0; FALLBACK_MODELS[i] && count < max_models; i++) {
            strncpy(models[count], FALLBACK_MODELS[i], 63);
            models[count][63] = '\0';
            count++;
        }
        if (err_buf && err_buf[0] == '\0')
            snprintf(err_buf, err_buf_len, "API returned empty list — showing built-in models");
    }

    free(mb.data);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return count;
}
