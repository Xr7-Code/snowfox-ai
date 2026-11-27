// gemini.c (Grundgerüst – Streaming-Callback-Logik muss ergänzt werden)
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "gemini.h"
#include "cJSON.h"

struct StreamBuf {
    char *data;
    size_t len;
    chunk_cb cb;
};

static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    struct StreamBuf *sb = userdata;
    size_t total = size * nmemb;
    sb->data = realloc(sb->data, sb->len + total + 1);
    memcpy(sb->data + sb->len, ptr, total);
    sb->len += total;
    sb->data[sb->len] = '\0';

    // Zeilenweise parsen: SSE-Zeilen beginnen mit "data: "
    char *line = sb->data;
    char *nl;
    while ((nl = strchr(line, '\n')) != NULL) {
        *nl = '\0';
        if (strncmp(line, "data: ", 6) == 0) {
            cJSON *root = cJSON_Parse(line + 6);
            if (root) {
                cJSON *cands = cJSON_GetObjectItem(root, "candidates");
                if (cands && cJSON_IsArray(cands)) {
                    cJSON *c0 = cJSON_GetArrayItem(cands, 0);
                    cJSON *content = cJSON_GetObjectItem(c0, "content");
                    cJSON *parts = cJSON_GetObjectItem(content, "parts");
                    if (parts && cJSON_IsArray(parts)) {
                        cJSON *p0 = cJSON_GetArrayItem(parts, 0);
                        cJSON *text = cJSON_GetObjectItem(p0, "text");
                        if (text && text->valuestring && sb->cb)
                            sb->cb(text->valuestring);
                    }
                }
                cJSON_Delete(root);
            }
        }
        line = nl + 1;
    }
    // Rest für nächsten Callback aufheben
    size_t rest = sb->len - (line - sb->data);
    memmove(sb->data, line, rest);
    sb->len = rest;
    sb->data[sb->len] = '\0';
    return total;
}

int gemini_stream_chat(const char *api_key, const char *prompt, chunk_cb on_chunk) {
    CURL *curl = curl_easy_init();
    if (!curl) return -1;

    char url[512];
    snprintf(url, sizeof(url),
        "https://generativelanguage.googleapis.com/v1beta/models/gemini-2.0-flash:streamGenerateContent?alt=sse&key=%s",
        api_key);

    // Request-Body bauen
    cJSON *root = cJSON_CreateObject();
    cJSON *contents = cJSON_AddArrayToObject(root, "contents");
    cJSON *c0 = cJSON_CreateObject();
    cJSON *parts = cJSON_AddArrayToObject(c0, "parts");
    cJSON *p0 = cJSON_CreateObject();
    cJSON_AddStringToObject(p0, "text", prompt);
    cJSON_AddItemToArray(parts, p0);
    cJSON_AddItemToArray(contents, c0);
    char *body = cJSON_PrintUnformatted(root);

    struct StreamBuf sb = {NULL, 0, on_chunk};

    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sb);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    if (res != CURLE_OK) {
        fprintf(stderr, "curl error: %s\n", curl_easy_strerror(res));
    }
    if (http_code == 429) {
        // TODO: exponentielles Backoff einbauen
        fprintf(stderr, "Rate Limit erreicht (429) – warte und versuche erneut.\n");
    }

    free(body);
    free(sb.data);
    cJSON_Delete(root);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return (res == CURLE_OK && http_code == 200) ? 0 : -1;
}
