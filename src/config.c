#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "cJSON.h"
#include "config.h"

#define MAX_PROVIDERS 32

static ProviderConfig g_providers[MAX_PROVIDERS];
static int g_provider_count = 0;
static char g_active_id[CFG_ID_MAX] = "gemini";
static cJSON *g_root = NULL;
static char g_config_dir[CFG_PATH_MAX];
static char g_context_dir[CFG_PATH_MAX];

typedef struct {
    const char *id;
    ProviderKind kind;
    const char *base;
    const char *model;
    const char *env_name;
} DefaultProvider;

static const DefaultProvider DEFAULTS[] = {
    { "gemini",     PROVIDER_GEMINI,     "https://generativelanguage.googleapis.com/v1beta", "gemini-2.5-flash",        "GEMINI_API_KEY" },
    { "openai",     PROVIDER_OPENAI,     "https://api.openai.com/v1",                         "gpt-4.1-mini",            "OPENAI_API_KEY" },
    { "anthropic",  PROVIDER_ANTHROPIC,  "https://api.anthropic.com/v1",                      "claude-sonnet-4-5",       "ANTHROPIC_API_KEY" },
    { "openrouter", PROVIDER_OPENAI,     "https://openrouter.ai/api/v1",                     "openai/gpt-4.1-mini",     "OPENROUTER_API_KEY" },
    { "groq",       PROVIDER_OPENAI,     "https://api.groq.com/openai/v1",                   "llama-3.3-70b-versatile", "GROQ_API_KEY" },
    { "mistral",    PROVIDER_OPENAI,     "https://api.mistral.ai/v1",                        "mistral-large-latest",    "MISTRAL_API_KEY" },
    { "ollama",     PROVIDER_OPENAI,     "http://localhost:11434/v1",                        "llama3.2",                NULL },
    { NULL, 0, NULL, NULL, NULL }
};

static void copy_str(char *dst, size_t size, const char *src) {
    if (!dst || size == 0) return;
    if (!src) src = "";
    snprintf(dst, size, "%s", src);
}

static void mkdir_p(const char *path) {
    if (!path || !*path) return;
    char tmp[CFG_PATH_MAX];
    copy_str(tmp, sizeof(tmp), path);
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void build_paths(void) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg) {
        snprintf(g_config_dir, sizeof(g_config_dir), "%s/snowfox", xdg);
    } else if (home && *home) {
        snprintf(g_config_dir, sizeof(g_config_dir), "%s/.config/snowfox", home);
    } else {
        snprintf(g_config_dir, sizeof(g_config_dir), "/tmp/snowfox");
    }
    snprintf(g_context_dir, sizeof(g_context_dir), "%.1014s/contexts",
             g_config_dir);
    mkdir_p(g_config_dir);
    mkdir_p(g_context_dir);
}

const char *config_dir(void) { return g_config_dir; }
const char *config_context_dir(void) { return g_context_dir; }

const char *provider_kind_name(ProviderKind kind) {
    switch (kind) {
        case PROVIDER_GEMINI:    return "gemini";
        case PROVIDER_ANTHROPIC: return "anthropic";
        default:                 return "openai";
    }
}

ProviderKind provider_kind_parse(const char *s) {
    if (!s) return PROVIDER_OPENAI;
    if (strcasecmp(s, "gemini") == 0 || strcasecmp(s, "google") == 0)
        return PROVIDER_GEMINI;
    if (strcasecmp(s, "anthropic") == 0 || strcasecmp(s, "claude") == 0)
        return PROVIDER_ANTHROPIC;
    return PROVIDER_OPENAI;
}

const char *provider_default_base(ProviderKind kind) {
    switch (kind) {
        case PROVIDER_GEMINI:    return "https://generativelanguage.googleapis.com/v1beta";
        case PROVIDER_ANTHROPIC: return "https://api.anthropic.com/v1";
        default:                 return "https://api.openai.com/v1";
    }
}

const char *provider_default_model(ProviderKind kind) {
    switch (kind) {
        case PROVIDER_GEMINI:    return "gemini-2.5-flash";
        case PROVIDER_ANTHROPIC: return "claude-sonnet-4-5";
        default:                 return "gpt-4.1-mini";
    }
}

static ProviderConfig *find_mut(const char *id) {
    if (!id) return NULL;
    for (int i = 0; i < g_provider_count; i++) {
        if (strcmp(g_providers[i].id, id) == 0) return &g_providers[i];
    }
    return NULL;
}

ProviderConfig *config_provider_find(const char *id) {
    return find_mut(id);
}

ProviderConfig *config_provider_at(int index) {
    if (index < 0 || index >= g_provider_count) return NULL;
    return &g_providers[index];
}

int config_provider_count(void) { return g_provider_count; }

ProviderConfig *config_provider_active(void) {
    ProviderConfig *p = find_mut(g_active_id);
    if (p) return p;
    if (g_provider_count > 0) return &g_providers[0];
    return NULL;
}

int config_set_active_provider(const char *id) {
    if (!find_mut(id)) return 0;
    copy_str(g_active_id, sizeof(g_active_id), id);
    config_save();
    return 1;
}

int config_add_provider(const char *id, ProviderKind kind, const char *base_url) {
    if (!id || !*id) return 0;
    if (strlen(id) >= CFG_ID_MAX) return 0;
    for (const char *p = id; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '-' || *p == '_'))
            return 0;
    }

    ProviderConfig *p = find_mut(id);
    if (!p) {
        if (g_provider_count >= MAX_PROVIDERS) return 0;
        p = &g_providers[g_provider_count++];
        memset(p, 0, sizeof(*p));
        copy_str(p->id, sizeof(p->id), id);
        copy_str(p->base_url, sizeof(p->base_url),
                 (base_url && *base_url) ? base_url : provider_default_base(kind));
        copy_str(p->model, sizeof(p->model), provider_default_model(kind));
    } else if (base_url && *base_url) {
        copy_str(p->base_url, sizeof(p->base_url), base_url);
    }
    p->kind = kind;
    config_save();
    return 1;
}

int config_remove_provider(const char *id) {
    if (!id || g_provider_count <= 1) return 0;
    int found = -1;
    for (int i = 0; i < g_provider_count; i++) {
        if (strcmp(g_providers[i].id, id) == 0) { found = i; break; }
    }
    if (found < 0) return 0;

    for (int i = found; i < g_provider_count - 1; i++)
        g_providers[i] = g_providers[i + 1];
    g_provider_count--;

    if (strcmp(g_active_id, id) == 0)
        copy_str(g_active_id, sizeof(g_active_id), g_providers[0].id);

    config_save();
    return 1;
}

static int add_default_provider(const DefaultProvider *d) {
    if (g_provider_count >= MAX_PROVIDERS) return 0;
    ProviderConfig *p = &g_providers[g_provider_count++];
    memset(p, 0, sizeof(*p));
    copy_str(p->id, sizeof(p->id), d->id);
    p->kind = d->kind;
    copy_str(p->base_url, sizeof(p->base_url), d->base);
    copy_str(p->model, sizeof(p->model), d->model);
    return 1;
}

static void add_all_defaults(void) {
    for (int i = 0; DEFAULTS[i].id; i++)
        add_default_provider(&DEFAULTS[i]);
}

static char *read_whole_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

static void load_legacy_config(const char *text) {
    char *copy = strdup(text ? text : "");
    if (!copy) return;
    char *saveptr = NULL;
    char *line = strtok_r(copy, "\n", &saveptr);
    while (line) {
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            char *key = line;
            char *val = eq + 1;
            while (*key == ' ' || *key == '\t') key++;
            char *ke = key + strlen(key);
            while (ke > key && isspace((unsigned char)ke[-1])) *--ke = '\0';
            while (*val == ' ' || *val == '\t') val++;
            char *ve = val + strlen(val);
            while (ve > val && isspace((unsigned char)ve[-1])) *--ve = '\0';

            ProviderConfig *gem = find_mut("gemini");
            if (!gem) {
                for (int i = 0; DEFAULTS[i].id; i++) {
                    if (strcmp(DEFAULTS[i].id, "gemini") == 0) {
                        add_default_provider(&DEFAULTS[i]);
                        gem = find_mut("gemini");
                        break;
                    }
                }
            }
            if (gem && strcmp(key, "api_key") == 0)
                copy_str(gem->api_key, sizeof(gem->api_key), val);
            if (gem && strcmp(key, "model") == 0)
                copy_str(gem->model, sizeof(gem->model), val);
        }
        line = strtok_r(NULL, "\n", &saveptr);
    }
    free(copy);
}

static void load_providers_from_json(void) {
    cJSON *providers = cJSON_GetObjectItemCaseSensitive(g_root, "providers");
    if (!cJSON_IsObject(providers)) return;

    cJSON *item = NULL;
    cJSON_ArrayForEach(item, providers) {
        if (!item->string || g_provider_count >= MAX_PROVIDERS) continue;
        ProviderConfig *p = &g_providers[g_provider_count++];
        memset(p, 0, sizeof(*p));
        copy_str(p->id, sizeof(p->id), item->string);

        cJSON *kind = cJSON_GetObjectItemCaseSensitive(item, "kind");
        if (cJSON_IsString(kind) && kind->valuestring)
            p->kind = provider_kind_parse(kind->valuestring);
        else if (strcmp(p->id, "gemini") == 0)
            p->kind = PROVIDER_GEMINI;
        else if (strcmp(p->id, "anthropic") == 0)
            p->kind = PROVIDER_ANTHROPIC;
        else
            p->kind = PROVIDER_OPENAI;

        cJSON *base = cJSON_GetObjectItemCaseSensitive(item, "base_url");
        cJSON *key  = cJSON_GetObjectItemCaseSensitive(item, "api_key");
        cJSON *model = cJSON_GetObjectItemCaseSensitive(item, "model");
        copy_str(p->base_url, sizeof(p->base_url),
                 (cJSON_IsString(base) && base->valuestring) ? base->valuestring
                                                             : provider_default_base(p->kind));
        copy_str(p->api_key, sizeof(p->api_key),
                 (cJSON_IsString(key) && key->valuestring) ? key->valuestring : "");
        copy_str(p->model, sizeof(p->model),
                 (cJSON_IsString(model) && model->valuestring) ? model->valuestring
                                                               : provider_default_model(p->kind));
    }
}

static void apply_env_keys(void) {
    for (int i = 0; i < g_provider_count; i++) {
        if (g_providers[i].api_key[0]) continue;
        for (int d = 0; DEFAULTS[d].id; d++) {
            if (strcmp(DEFAULTS[d].id, g_providers[i].id) == 0 &&
                DEFAULTS[d].env_name) {
                const char *env = getenv(DEFAULTS[d].env_name);
                if (env && *env) {
                    copy_str(g_providers[i].api_key,
                             sizeof(g_providers[i].api_key), env);
                    g_providers[i].key_from_env = 1;
                }
                break;
            }
        }
    }
}

void config_init(void) {
    build_paths();

    char path[CFG_PATH_MAX + 16];
    snprintf(path, sizeof(path), "%s/ai.conf", g_config_dir);

    size_t len = 0;
    char *text = read_whole_file(path, &len);
    int fresh = (text == NULL);
    int legacy = 0;

    if (text) {
        g_root = cJSON_Parse(text);
        if (!g_root) {
            legacy = 1;
            g_root = cJSON_CreateObject();
            add_all_defaults();
            load_legacy_config(text);
        }
        free(text);
    } else {
        g_root = cJSON_CreateObject();
    }

    if (!legacy) {
        load_providers_from_json();
        if (g_provider_count == 0) {
            add_all_defaults();
            fresh = 1;
        }
    }

    cJSON *active = cJSON_GetObjectItemCaseSensitive(g_root, "active_provider");
    if (cJSON_IsString(active) && active->valuestring)
        copy_str(g_active_id, sizeof(g_active_id), active->valuestring);

    if (!find_mut(g_active_id) && g_provider_count > 0)
        copy_str(g_active_id, sizeof(g_active_id), g_providers[0].id);

    apply_env_keys();

    if (fresh || legacy) config_save();
}

void config_shutdown(void) {
    if (g_root) cJSON_Delete(g_root);
    g_root = NULL;
    g_provider_count = 0;
}

void config_save(void) {
    if (!g_root) g_root = cJSON_CreateObject();
    build_paths();

    cJSON_DeleteItemFromObjectCaseSensitive(g_root, "active_provider");
    cJSON_AddStringToObject(g_root, "active_provider", g_active_id);
    cJSON_DeleteItemFromObjectCaseSensitive(g_root, "version");
    cJSON_AddNumberToObject(g_root, "version", 2);

    cJSON *providers = cJSON_CreateObject();
    for (int i = 0; i < g_provider_count; i++) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "kind", provider_kind_name(g_providers[i].kind));
        cJSON_AddStringToObject(p, "base_url", g_providers[i].base_url);
        if (!g_providers[i].key_from_env)
            cJSON_AddStringToObject(p, "api_key", g_providers[i].api_key);
        cJSON_AddStringToObject(p, "model", g_providers[i].model);
        cJSON_AddItemToObject(providers, g_providers[i].id, p);
    }
    cJSON_DeleteItemFromObjectCaseSensitive(g_root, "providers");
    cJSON_AddItemToObject(g_root, "providers", providers);

    char *out = cJSON_Print(g_root);
    if (!out) return;

    char path[CFG_PATH_MAX + 16], tmp[CFG_PATH_MAX + 24];
    snprintf(path, sizeof(path), "%s/ai.conf", g_config_dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    FILE *f = fopen(tmp, "w");
    if (f) {
        fputs(out, f);
        fputc('\n', f);
        fclose(f);
        chmod(tmp, 0600);
        if (rename(tmp, path) != 0) remove(tmp);
    }
    free(out);
}

int config_get_string_array(const char *key, char ***out) {
    if (out) *out = NULL;
    if (!g_root || !key || !out) return 0;
    cJSON *arr = cJSON_GetObjectItemCaseSensitive(g_root, key);
    if (!cJSON_IsArray(arr)) return 0;

    int n = cJSON_GetArraySize(arr);
    if (n <= 0) return 0;
    char **list = calloc((size_t)n, sizeof(char *));
    if (!list) return 0;
    int count = 0;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        if (cJSON_IsString(item) && item->valuestring)
            list[count++] = strdup(item->valuestring);
    }
    *out = list;
    return count;
}

void config_set_string_array(const char *key, const char **values, int count) {
    if (!g_root || !key) return;
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        if (values[i]) cJSON_AddItemToArray(arr, cJSON_CreateString(values[i]));
    }
    cJSON_DeleteItemFromObjectCaseSensitive(g_root, key);
    cJSON_AddItemToObject(g_root, key, arr);
    config_save();
}
