#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <stdarg.h>
#include <curl/curl.h>

#include "ai.h"
#include "cJSON.h"

#define AI_CONTEXT_MAX_CHARS 1200000
#define RAW_KEEP (4 * 1024 * 1024)

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Buf;

static void buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + extra + 1) cap *= 2;
    char *n = realloc(b->data, cap);
    if (!n) return;
    b->data = n;
    b->cap = cap;
}

static void buf_append(Buf *b, const char *s, size_t n) {
    buf_reserve(b, n);
    if (!b->data) return;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void buf_puts(Buf *b, const char *s) {
    if (s) buf_append(b, s, strlen(s));
}

static void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static int cmp_model_name(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}

static void copy_str(char *dst, size_t size, const char *src) {
    if (!dst || size == 0) return;
    if (!src) src = "";
    snprintf(dst, size, "%s", src);
}

static char *xstrdup(const char *s) {
    if (!s) s = "";
    char *p = strdup(s);
    return p;
}

/* ── context ─────────────────────────────────────────────────────────────── */

void ai_context_init(AiContext *ctx) {
    ctx->messages = NULL;
    ctx->count = 0;
    ctx->capacity = 0;
}

static void context_trim(AiContext *ctx) {
    size_t total = 0;
    for (int i = 0; i < ctx->count; i++)
        total += strlen(ctx->messages[i].content);

    while (total > AI_CONTEXT_MAX_CHARS && ctx->count > 4) {
        total -= strlen(ctx->messages[0].content);
        total -= strlen(ctx->messages[1].content);
        free(ctx->messages[0].role);
        free(ctx->messages[0].content);
        free(ctx->messages[1].role);
        free(ctx->messages[1].content);
        memmove(ctx->messages, ctx->messages + 2,
                (size_t)(ctx->count - 2) * sizeof(AiMessage));
        ctx->count -= 2;
    }
}

void ai_context_add(AiContext *ctx, const char *role, const char *content) {
    if (ctx->count >= ctx->capacity) {
        int cap = ctx->capacity ? ctx->capacity * 2 : 8;
        AiMessage *n = realloc(ctx->messages, (size_t)cap * sizeof(AiMessage));
        if (!n) return;
        ctx->messages = n;
        ctx->capacity = cap;
    }
    ctx->messages[ctx->count].role = xstrdup(role ? role : "user");
    ctx->messages[ctx->count].content = xstrdup(content ? content : "");
    ctx->count++;
    context_trim(ctx);
}

static void context_pop_last(AiContext *ctx) {
    if (ctx->count <= 0) return;
    ctx->count--;
    free(ctx->messages[ctx->count].role);
    free(ctx->messages[ctx->count].content);
    ctx->messages[ctx->count].role = NULL;
    ctx->messages[ctx->count].content = NULL;
}

void ai_context_free(AiContext *ctx) {
    for (int i = 0; i < ctx->count; i++) {
        free(ctx->messages[i].role);
        free(ctx->messages[i].content);
    }
    free(ctx->messages);
    ctx->messages = NULL;
    ctx->count = 0;
    ctx->capacity = 0;
}

void ai_context_clear(AiContext *ctx) {
    for (int i = 0; i < ctx->count; i++) {
        free(ctx->messages[i].role);
        free(ctx->messages[i].content);
    }
    ctx->count = 0;
}

/* ── URL / HTTP helpers ──────────────────────────────────────────────────── */

static void url_join(char *out, size_t outsz, const char *base, const char *path) {
    if (!base) base = "";
    size_t n = strlen(base);
    while (n > 0 && base[n - 1] == '/') n--;
    if (path && path[0] == '/')
        snprintf(out, outsz, "%.*s%s", (int)n, base, path);
    else
        snprintf(out, outsz, "%.*s/%s", (int)n, base, path ? path : "");
}

static int provider_is_local(const ProviderConfig *p) {
    if (!p) return 0;
    const char *u = p->base_url;
    const char *start = strstr(u, "://");
    start = start ? start + 3 : u;
    const char *end = start;
    while (*end && *end != '/' && *end != ':' && *end != '?' && *end != '#')
        end++;

    char host[256];
    size_t n = (size_t)(end - start);
    if (n >= sizeof(host)) n = sizeof(host) - 1;
    memcpy(host, start, n);
    host[n] = '\0';

    if (strcmp(host, "localhost") == 0 || strcmp(host, "127.0.0.1") == 0 ||
        strcmp(host, "0.0.0.0") == 0 || strcmp(host, "[::1]") == 0)
        return 1;
    if (strncmp(host, "192.168.", 8) == 0) return 1;
    if (strncmp(host, "10.", 3) == 0) return 1;
    if (strncmp(host, "172.", 4) == 0) {
        long second = strtol(host + 4, NULL, 10);
        if (second >= 16 && second <= 31) return 1;
    }
    return 0;
}

static int provider_needs_key(const ProviderConfig *p) {
    if (!p) return 1;
    if (p->kind == PROVIDER_GEMINI || p->kind == PROVIDER_ANTHROPIC) return 1;
    return !provider_is_local(p);
}

static void strip_trailing_slash(char *s) {
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == '/') s[--n] = '\0';
}

static void endpoint_for_chat(const ProviderConfig *p, char *out, size_t outsz) {
    char base[CFG_URL_MAX];
    copy_str(base, sizeof(base), p->base_url);
    strip_trailing_slash(base);

    if (p->kind == PROVIDER_GEMINI) {
        char model[CFG_MODEL_MAX];
        copy_str(model, sizeof(model), p->model);
        char *m = model;
        if (strncmp(m, "models/", 7) == 0) m += 7;
        snprintf(out, outsz, "%s/models/%s:streamGenerateContent?alt=sse", base, m);
    } else if (p->kind == PROVIDER_ANTHROPIC) {
        if (strstr(base, "/messages") && strlen(base) >= 9 &&
            strcmp(base + strlen(base) - 9, "/messages") == 0)
            snprintf(out, outsz, "%s", base);
        else
            url_join(out, outsz, base, "messages");
    } else {
        size_t n = strlen(base);
        if (n >= 17 && strcmp(base + n - 17, "/chat/completions") == 0)
            snprintf(out, outsz, "%s", base);
        else
            url_join(out, outsz, base, "chat/completions");
    }
}

static void endpoint_for_models(const ProviderConfig *p, char *out, size_t outsz) {
    char base[CFG_URL_MAX];
    copy_str(base, sizeof(base), p->base_url);
    strip_trailing_slash(base);

    if (p->kind == PROVIDER_ANTHROPIC)
        url_join(out, outsz, base, "models?limit=100");
    else
        url_join(out, outsz, base, "models");
}

static void extract_error_message(const char *body, char *out, size_t outsz) {
    if (outsz == 0) return;
    out[0] = '\0';
    if (!body) return;

    cJSON *root = cJSON_Parse(body);
    if (root) {
        cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
        cJSON *msg = NULL;
        if (cJSON_IsObject(err))
            msg = cJSON_GetObjectItemCaseSensitive(err, "message");
        if (!cJSON_IsString(msg))
            msg = cJSON_GetObjectItemCaseSensitive(root, "message");
        if (!cJSON_IsString(msg))
            msg = cJSON_GetObjectItemCaseSensitive(root, "detail");
        if (cJSON_IsString(msg) && msg->valuestring) {
            copy_str(out, outsz, msg->valuestring);
            cJSON_Delete(root);
            return;
        }
        cJSON_Delete(root);
    }

    const char *p = body;
    while (*p && isspace((unsigned char)*p)) p++;
    size_t n = strlen(p);
    if (n >= outsz) n = outsz - 1;
    memcpy(out, p, n);
    out[n] = '\0';
    for (size_t i = 0; out[i]; i++) {
        if (out[i] == '\n' || out[i] == '\r' || out[i] == '\t') out[i] = ' ';
    }
}

static void make_error(char **error_out, const char *fmt, ...) {
    if (!error_out) return;
    va_list ap;
    va_start(ap, fmt);
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    *error_out = xstrdup(buf);
}

static int append_text_part(Buf *out, cJSON *item, const char *key) {
    cJSON *txt = cJSON_GetObjectItemCaseSensitive(item, key);
    if (cJSON_IsString(txt) && txt->valuestring && txt->valuestring[0]) {
        buf_puts(out, txt->valuestring);
        return 1;
    }
    return 0;
}

static int extract_text_from_json(cJSON *root, ProviderKind kind, Buf *out) {
    int got = 0;
    if (!root) return 0;

    if (kind == PROVIDER_GEMINI) {
        cJSON *cands = cJSON_GetObjectItemCaseSensitive(root, "candidates");
        if (cJSON_IsArray(cands)) {
            cJSON *cand = NULL;
            cJSON_ArrayForEach(cand, cands) {
                cJSON *content = cJSON_GetObjectItemCaseSensitive(cand, "content");
                cJSON *parts = content ? cJSON_GetObjectItemCaseSensitive(content, "parts") : NULL;
                if (cJSON_IsArray(parts)) {
                    cJSON *part = NULL;
                    cJSON_ArrayForEach(part, parts) {
                        cJSON *thought = cJSON_GetObjectItemCaseSensitive(part, "thought");
                        if (cJSON_IsBool(thought) && cJSON_IsTrue(thought)) continue;
                        got |= append_text_part(out, part, "text");
                    }
                }
            }
        }
    } else if (kind == PROVIDER_ANTHROPIC) {
        cJSON *content = cJSON_GetObjectItemCaseSensitive(root, "content");
        if (cJSON_IsArray(content)) {
            cJSON *part = NULL;
            cJSON_ArrayForEach(part, content) {
                cJSON *type = cJSON_GetObjectItemCaseSensitive(part, "type");
                if (cJSON_IsString(type) && type->valuestring &&
                    strcmp(type->valuestring, "text") != 0) continue;
                got |= append_text_part(out, part, "text");
            }
        }
    } else {
        cJSON *choices = cJSON_GetObjectItemCaseSensitive(root, "choices");
        if (cJSON_IsArray(choices)) {
            cJSON *choice = cJSON_GetArrayItem(choices, 0);
            if (choice) {
                cJSON *msg = cJSON_GetObjectItemCaseSensitive(choice, "message");
                cJSON *delta = cJSON_GetObjectItemCaseSensitive(choice, "delta");
                cJSON *content = msg ? cJSON_GetObjectItemCaseSensitive(msg, "content") : NULL;
                if (!content)
                    content = delta ? cJSON_GetObjectItemCaseSensitive(delta, "content") : NULL;
                if (cJSON_IsString(content) && content->valuestring) {
                    buf_puts(out, content->valuestring);
                    got = 1;
                } else if (cJSON_IsArray(content)) {
                    cJSON *part = NULL;
                    cJSON_ArrayForEach(part, content) {
                        got |= append_text_part(out, part, "text");
                    }
                }
            }
        }
    }
    return got;
}

/* ── SSE stream state ────────────────────────────────────────────────────── */

typedef struct {
    Buf pending;
    Buf reply;
    Buf raw;
    ai_chunk_cb cb;
    void *ud;
    ProviderKind kind;
    int got_chunk;
    int error;
    char error_msg[512];
} StreamState;

static void stream_emit(StreamState *st, const char *text) {
    if (!text || !*text) return;
    st->got_chunk = 1;
    buf_puts(&st->reply, text);
    if (st->cb) st->cb(text, st->ud);
}

static void process_sse_data(StreamState *st, const char *data) {
    if (!data || !*data) return;
    if (strcmp(data, "[DONE]") == 0) return;

    cJSON *root = cJSON_Parse(data);
    if (!root) return;

    cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
    if (err) {
        cJSON *msg = NULL;
        if (cJSON_IsObject(err))
            msg = cJSON_GetObjectItemCaseSensitive(err, "message");
        if (cJSON_IsString(msg) && msg->valuestring)
            copy_str(st->error_msg, sizeof(st->error_msg), msg->valuestring);
        else
            copy_str(st->error_msg, sizeof(st->error_msg), "The API returned an error.");
        st->error = 1;
        cJSON_Delete(root);
        return;
    }

    if (st->kind == PROVIDER_ANTHROPIC) {
        cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
        if (cJSON_IsString(type) && type->valuestring &&
            strcmp(type->valuestring, "content_block_delta") == 0) {
            cJSON *delta = cJSON_GetObjectItemCaseSensitive(root, "delta");
            cJSON *text = delta ? cJSON_GetObjectItemCaseSensitive(delta, "text") : NULL;
            if (cJSON_IsString(text) && text->valuestring)
                stream_emit(st, text->valuestring);
        }
    } else if (st->kind == PROVIDER_GEMINI) {
        Buf tmp = {0};
        if (extract_text_from_json(root, st->kind, &tmp) && tmp.data) {
            stream_emit(st, tmp.data);
        } else {
            cJSON *feedback = cJSON_GetObjectItemCaseSensitive(root, "promptFeedback");
            cJSON *reason = feedback ? cJSON_GetObjectItemCaseSensitive(feedback, "blockReason") : NULL;
            if (cJSON_IsString(reason) && reason->valuestring) {
                snprintf(st->error_msg, sizeof(st->error_msg),
                         "Request blocked by the safety filter (%s).", reason->valuestring);
                st->error = 1;
            }
        }
        buf_free(&tmp);
    } else {
        Buf tmp = {0};
        if (extract_text_from_json(root, st->kind, &tmp) && tmp.data)
            stream_emit(st, tmp.data);
        buf_free(&tmp);
    }

    cJSON_Delete(root);
}

static void process_sse_line(StreamState *st, char *line) {
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == '\n'))
        line[--n] = '\0';

    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "data:", 5) != 0) return;
    p += 5;
    while (*p == ' ') p++;
    process_sse_data(st, p);
}

static size_t stream_write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    StreamState *st = userdata;
    size_t total = size * nmemb;

    if (st->raw.len < RAW_KEEP) {
        size_t keep = RAW_KEEP - st->raw.len;
        if (keep > total) keep = total;
        buf_append(&st->raw, ptr, keep);
    }

    buf_append(&st->pending, ptr, total);
    if (!st->pending.data) return total;

    char *start = st->pending.data;
    char *nl;
    while ((nl = strchr(start, '\n')) != NULL) {
        *nl = '\0';
        process_sse_line(st, start);
        start = nl + 1;
    }
    size_t rest = (size_t)(st->pending.data + st->pending.len - start);
    if (rest > 0)
        memmove(st->pending.data, start, rest);
    st->pending.len = rest;
    st->pending.data[rest] = '\0';
    return total;
}

static size_t memory_write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    Buf *b = userdata;
    size_t total = size * nmemb;
    buf_append(b, ptr, total);
    return total;
}

/* ── request construction ────────────────────────────────────────────────── */

static void add_context_messages(cJSON *arr, const AiContext *ctx, ProviderKind kind) {
    for (int i = 0; i < ctx->count; i++) {
        cJSON *msg = cJSON_CreateObject();
        const char *role = ctx->messages[i].role;
        if (kind == PROVIDER_GEMINI && role && strcmp(role, "assistant") == 0)
            role = "model";
        cJSON_AddStringToObject(msg, "role", role ? role : "user");
        cJSON *parts = cJSON_AddArrayToObject(msg, "parts");
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "text", ctx->messages[i].content);
        cJSON_AddItemToArray(parts, p);
        cJSON_AddItemToArray(arr, msg);
    }
}

static char *build_body(const ProviderConfig *p, const char *system,
                        const AiContext *ctx) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;

    if (p->kind == PROVIDER_GEMINI) {
        if (system && *system) {
            cJSON *si = cJSON_CreateObject();
            cJSON *parts = cJSON_AddArrayToObject(si, "parts");
            cJSON *part = cJSON_CreateObject();
            cJSON_AddStringToObject(part, "text", system);
            cJSON_AddItemToArray(parts, part);
            cJSON_AddItemToObject(root, "systemInstruction", si);
        }
        cJSON *contents = cJSON_AddArrayToObject(root, "contents");
        add_context_messages(contents, ctx, p->kind);
    } else if (p->kind == PROVIDER_ANTHROPIC) {
        cJSON_AddStringToObject(root, "model", p->model);
        cJSON_AddNumberToObject(root, "max_tokens", 8192);
        cJSON_AddBoolToObject(root, "stream", 1);
        if (system && *system) cJSON_AddStringToObject(root, "system", system);
        cJSON *messages = cJSON_AddArrayToObject(root, "messages");
        for (int i = 0; i < ctx->count; i++) {
            cJSON *msg = cJSON_CreateObject();
            cJSON_AddStringToObject(msg, "role",
                                    (strcmp(ctx->messages[i].role, "assistant") == 0)
                                        ? "assistant" : "user");
            cJSON_AddStringToObject(msg, "content", ctx->messages[i].content);
            cJSON_AddItemToArray(messages, msg);
        }
    } else {
        cJSON_AddStringToObject(root, "model", p->model);
        cJSON_AddBoolToObject(root, "stream", 1);
        cJSON *messages = cJSON_AddArrayToObject(root, "messages");
        if (system && *system) {
            cJSON *sys = cJSON_CreateObject();
            cJSON_AddStringToObject(sys, "role", "system");
            cJSON_AddStringToObject(sys, "content", system);
            cJSON_AddItemToArray(messages, sys);
        }
        for (int i = 0; i < ctx->count; i++) {
            cJSON *msg = cJSON_CreateObject();
            cJSON_AddStringToObject(msg, "role",
                                    (strcmp(ctx->messages[i].role, "assistant") == 0)
                                        ? "assistant" : "user");
            cJSON_AddStringToObject(msg, "content", ctx->messages[i].content);
            cJSON_AddItemToArray(messages, msg);
        }
    }

    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return body;
}

static struct curl_slist *build_headers(const ProviderConfig *p) {
    struct curl_slist *h = NULL;
    h = curl_slist_append(h, "Content-Type: application/json");
    h = curl_slist_append(h, "Accept: text/event-stream");
    h = curl_slist_append(h, "User-Agent: SnowFox-AI/2.0");

    if (p->kind == PROVIDER_GEMINI) {
        char auth[CFG_KEY_MAX + 32];
        snprintf(auth, sizeof(auth), "x-goog-api-key: %s", p->api_key);
        h = curl_slist_append(h, auth);
    } else if (p->kind == PROVIDER_ANTHROPIC) {
        char auth[CFG_KEY_MAX + 32];
        snprintf(auth, sizeof(auth), "x-api-key: %s", p->api_key);
        h = curl_slist_append(h, auth);
        h = curl_slist_append(h, "anthropic-version: 2023-06-01");
    } else if (p->api_key[0]) {
        char auth[CFG_KEY_MAX + 32];
        snprintf(auth, sizeof(auth), "Authorization: Bearer %s", p->api_key);
        h = curl_slist_append(h, auth);
    }
    if (p->kind == PROVIDER_OPENAI && strstr(p->base_url, "openrouter")) {
        h = curl_slist_append(h, "HTTP-Referer: https://github.com/snowfox-ai");
        h = curl_slist_append(h, "X-Title: SnowFox AI");
    }
    return h;
}

/* ── public API ──────────────────────────────────────────────────────────── */

int ai_stream_chat(const ProviderConfig *provider,
                   const char *system_prompt,
                   AiContext *ctx,
                   const char *prompt,
                   ai_chunk_cb on_chunk, void *userdata,
                   char **error_out) {
    if (error_out) *error_out = NULL;
    if (!provider || !ctx || !prompt) {
        make_error(error_out, "Internal error: missing request data.");
        return -1;
    }
    if (provider_needs_key(provider) && !provider->api_key[0]) {
        make_error(error_out,
                   "No API key for provider '%s'. Use /api to set one.",
                   provider->id);
        return -1;
    }
    if (!provider->model[0]) {
        make_error(error_out, "No model selected. Use /models or /model <name>.");
        return -1;
    }

    ai_context_add(ctx, "user", prompt);

    char *body = build_body(provider, system_prompt, ctx);
    if (!body) {
        context_pop_last(ctx);
        make_error(error_out, "Could not build the request body.");
        return -1;
    }

    char url[CFG_URL_MAX + CFG_MODEL_MAX + 128];
    endpoint_for_chat(provider, url, sizeof(url));

    StreamState st;
    memset(&st, 0, sizeof(st));
    st.cb = on_chunk;
    st.ud = userdata;
    st.kind = provider->kind;

    CURL *curl = curl_easy_init();
    if (!curl) {
        free(body);
        context_pop_last(ctx);
        make_error(error_out, "Could not initialise libcurl.");
        return -1;
    }

    struct curl_slist *headers = build_headers(provider);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, stream_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &st);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 600L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    /* Flush a final SSE event that was not terminated by a newline. */
    if (st.pending.data && st.pending.len > 0) {
        process_sse_line(&st, st.pending.data);
        st.pending.len = 0;
        st.pending.data[0] = '\0';
    }

    int ok = (res == CURLE_OK && http_code == 200 && !st.error);

    if (!ok) {
        char msg[1024];
        if (res != CURLE_OK) {
            snprintf(msg, sizeof(msg), "Network error: %s", curl_easy_strerror(res));
        } else if (st.error && st.error_msg[0]) {
            snprintf(msg, sizeof(msg), "%s", st.error_msg);
        } else {
            char detail[512];
            extract_error_message(st.raw.data, detail, sizeof(detail));
            if (detail[0])
                snprintf(msg, sizeof(msg), "API error HTTP %ld: %s", http_code, detail);
            else
                snprintf(msg, sizeof(msg), "API error HTTP %ld", http_code);
        }
        make_error(error_out, "%s", msg);
    }

    /* Non-streaming fallback: some compatible servers ignore stream=true. */
    if (ok && !st.got_chunk && st.raw.data) {
        cJSON *root = cJSON_Parse(st.raw.data);
        if (root) {
            Buf tmp = {0};
            if (extract_text_from_json(root, provider->kind, &tmp) && tmp.data)
                stream_emit(&st, tmp.data);
            buf_free(&tmp);
            cJSON_Delete(root);
        }
    }

    if (ok && !st.got_chunk) {
        make_error(error_out, "The model returned an empty response.");
        ok = 0;
    }

    if (ok) {
        ai_context_add(ctx, "assistant", st.reply.data ? st.reply.data : "");
    } else {
        context_pop_last(ctx);
    }

    free(body);
    buf_free(&st.pending);
    buf_free(&st.reply);
    buf_free(&st.raw);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return ok ? 0 : -1;
}

/* ── model discovery ─────────────────────────────────────────────────────── */

static void add_model(char models[][CFG_MODEL_MAX], int max_models,
                      int *count, const char *name) {
    if (!name || !*name || *count >= max_models) return;
    for (int i = 0; i < *count; i++) {
        if (strcmp(models[i], name) == 0) return;
    }
    copy_str(models[*count], CFG_MODEL_MAX, name);
    (*count)++;
}

static int fallback_models(const ProviderConfig *p,
                           char models[][CFG_MODEL_MAX], int max_models) {
    int n = 0;
    if (p->kind == PROVIDER_GEMINI) {
        const char *list[] = {
            "gemini-2.5-flash", "gemini-2.5-pro",
            "gemini-2.0-flash", "gemini-2.0-flash-lite", NULL
        };
        for (int i = 0; list[i]; i++) add_model(models, max_models, &n, list[i]);
    } else if (p->kind == PROVIDER_ANTHROPIC) {
        const char *list[] = {
            "claude-sonnet-4-5", "claude-haiku-4-5",
            "claude-opus-4-1", "claude-3-7-sonnet-latest", NULL
        };
        for (int i = 0; list[i]; i++) add_model(models, max_models, &n, list[i]);
    } else if (strstr(p->base_url, "openrouter")) {
        const char *list[] = {
            "openai/gpt-4.1-mini", "anthropic/claude-sonnet-4.5",
            "google/gemini-2.5-flash", "meta-llama/llama-3.3-70b-instruct", NULL
        };
        for (int i = 0; list[i]; i++) add_model(models, max_models, &n, list[i]);
    } else if (strstr(p->base_url, "groq")) {
        const char *list[] = {
            "llama-3.3-70b-versatile", "llama-3.1-8b-instant",
            "mixtral-8x7b-32768", NULL
        };
        for (int i = 0; list[i]; i++) add_model(models, max_models, &n, list[i]);
    } else if (strstr(p->base_url, "mistral")) {
        const char *list[] = {
            "mistral-large-latest", "mistral-small-latest",
            "codestral-latest", NULL
        };
        for (int i = 0; list[i]; i++) add_model(models, max_models, &n, list[i]);
    } else if (provider_is_local(p)) {
        const char *list[] = {
            "llama3.2", "qwen2.5-coder", "deepseek-coder-v2", "codellama", NULL
        };
        for (int i = 0; list[i]; i++) add_model(models, max_models, &n, list[i]);
    } else {
        const char *list[] = {
            "gpt-4.1-mini", "gpt-4.1", "gpt-4o-mini", "gpt-4o", NULL
        };
        for (int i = 0; list[i]; i++) add_model(models, max_models, &n, list[i]);
    }
    return n;
}

int ai_list_models(const ProviderConfig *provider,
                   char models[][CFG_MODEL_MAX], int max_models,
                   char *err_buf, size_t err_buf_len) {
    if (err_buf && err_buf_len) err_buf[0] = '\0';
    if (!provider || max_models <= 0) return 0;

    if (provider_needs_key(provider) && !provider->api_key[0]) {
        int n = fallback_models(provider, models, max_models);
        if (err_buf)
            snprintf(err_buf, err_buf_len,
                     "No API key - showing built-in model list.");
        return n;
    }

    char url[CFG_URL_MAX + 64];
    endpoint_for_models(provider, url, sizeof(url));

    CURL *curl = curl_easy_init();
    if (!curl) return fallback_models(provider, models, max_models);

    Buf body = {0};
    struct curl_slist *headers = build_headers(provider);

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, memory_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    int count = 0;
    char notice[512] = {0};

    if (res != CURLE_OK) {
        snprintf(notice, sizeof(notice), "Network error: %s", curl_easy_strerror(res));
    } else if (http_code != 200) {
        char detail[400];
        extract_error_message(body.data, detail, sizeof(detail));
        if (detail[0])
            snprintf(notice, sizeof(notice), "API error HTTP %ld: %s", http_code, detail);
        else
            snprintf(notice, sizeof(notice), "API error HTTP %ld", http_code);
    } else if (body.data) {
        cJSON *root = cJSON_Parse(body.data);
        if (root) {
            if (provider->kind == PROVIDER_GEMINI) {
                cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "models");
                cJSON *item = NULL;
                cJSON_ArrayForEach(item, arr) {
                    cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
                    cJSON *methods = cJSON_GetObjectItemCaseSensitive(item, "supportedGenerationMethods");
                    int supports = 0;
                    if (cJSON_IsArray(methods)) {
                        cJSON *m = NULL;
                        cJSON_ArrayForEach(m, methods) {
                            if (cJSON_IsString(m) && m->valuestring &&
                                strcmp(m->valuestring, "generateContent") == 0) {
                                supports = 1;
                                break;
                            }
                        }
                    }
                    if (supports && cJSON_IsString(name) && name->valuestring) {
                        const char *n = name->valuestring;
                        if (strncmp(n, "models/", 7) == 0) n += 7;
                        add_model(models, max_models, &count, n);
                    }
                }
            } else {
                cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "data");
                cJSON *item = NULL;
                cJSON_ArrayForEach(item, arr) {
                    cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
                    if (cJSON_IsString(id) && id->valuestring)
                        add_model(models, max_models, &count, id->valuestring);
                }
            }
            cJSON_Delete(root);
        }
    }

    int fell_back = 0;
    if (count == 0) {
        count = fallback_models(provider, models, max_models);
        fell_back = 1;
        if (!notice[0])
            snprintf(notice, sizeof(notice),
                     "API returned no models - showing built-in list.");
    }

    if (count > 1) {
        qsort(models, (size_t)count, CFG_MODEL_MAX, cmp_model_name);
    }

    if (err_buf && notice[0])
        snprintf(err_buf, err_buf_len, "%s", notice);
    (void)fell_back;

    buf_free(&body);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return count;
}
