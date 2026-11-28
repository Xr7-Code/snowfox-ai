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

struct MemoryBuf {
    char *data;
    size_t len;
};

static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    struct StreamBuf *sb = userdata;
    size_t total = size * nmemb;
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
    size_t rest = sb->len - (line - sb->data);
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

int gemini_stream_chat(const char *api_key, const char *model, const char *prompt, chunk_cb on_chunk) {
    if (!api_key || strlen(api_key) == 0) {
        on_chunk("\n[Error: No API Key set. Type /providers to set one.]\n");
        return -1;
    }
    if (!model || strlen(model) == 0) {
        on_chunk("\n[Error: No model selected. Type /models to choose one.]\n");
        return -1;
    }

    CURL *curl = curl_easy_init();
    if (!curl) return -1;

    char url[512];
    snprintf(url, sizeof(url),
        "https://generativelanguage.googleapis.com/v1beta/models/%s:streamGenerateContent?alt=sse",
        model);

    cJSON *root = cJSON_CreateObject();
    cJSON *contents = cJSON_AddArrayToObject(root, "contents");
    cJSON *c0 = cJSON_CreateObject();
    cJSON_AddStringToObject(c0, "role", "user");
    cJSON *parts = cJSON_AddArrayToObject(c0, "parts");
    cJSON *p0 = cJSON_CreateObject();
    cJSON_AddStringToObject(p0, "text", prompt);
    cJSON_AddItemToArray(parts, p0);
    cJSON_AddItemToArray(contents, c0);
    char *body = cJSON_PrintUnformatted(root);

    struct StreamBuf sb = {NULL, 0, on_chunk};
    
    // Headers: Content-Type und x-goog-api-key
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

    if (res != CURLE_OK) {
        on_chunk("\n[Network error]\n");
    } else if (http_code != 200) {
        on_chunk("\n[API Error Details]: ");
        if (sb.data) on_chunk(sb.data);
        on_chunk("\n");
    }

    free(body);
    free(sb.data);
    cJSON_Delete(root);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return (res == CURLE_OK && http_code == 200) ? 0 : -1;
}

int gemini_list_models(const char *api_key, char models[][64], int max_models) {
    if (!api_key || strlen(api_key) == 0) return 0;

    CURL *curl = curl_easy_init();
    if (!curl) return 0;

    char url[512] = "https://generativelanguage.googleapis.com/v1beta/models";

    struct MemoryBuf mb = {NULL, 0};
    
    // Header mit x-goog-api-key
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
    if (res == CURLE_OK && http_code == 200 && mb.data) {
        cJSON *root = cJSON_Parse(mb.data);
        if (root) {
            cJSON *models_array = cJSON_GetObjectItem(root, "models");
            if (models_array && cJSON_IsArray(models_array)) {
                cJSON *item = NULL;
                cJSON_ArrayForEach(item, models_array) {
                    cJSON *methods = cJSON_GetObjectItem(item, "supportedGenerationMethods");
                    cJSON *name = cJSON_GetObjectItem(item, "name");
                    
                    if (methods && cJSON_IsArray(methods) && name && cJSON_IsString(name)) {
                        int supports_gen = 0;
                        cJSON *method = NULL;
                        cJSON_ArrayForEach(method, methods) {
                            if (method->valuestring && strcmp(method->valuestring, "generateContent") == 0) {
                                supports_gen = 1;
                                break;
                            }
                        }
                        if (supports_gen && count < max_models) {
                            const char *m_name = strchr(name->valuestring, '/');
                            if (m_name) m_name++;
                            else m_name = name->valuestring;
                            
                            strncpy(models[count], m_name, 63);
                            models[count][63] = '\0';
                            count++;
                        }
                    }
                }
            }
            cJSON_Delete(root);
        }
    } else if (res == CURLE_OK && http_code != 200 && mb.data) {
        // Debug-Ausgabe bei API-Fehler (kann später auskommentiert werden)
        // fprintf(stderr, "Model List Error: %s\n", mb.data);
    }
    
    free(mb.data);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return count;
}
