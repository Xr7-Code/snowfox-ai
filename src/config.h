#ifndef CONFIG_H
#define CONFIG_H

#include <stddef.h>

#define CFG_ID_MAX     32
#define CFG_URL_MAX    256
#define CFG_KEY_MAX    512
#define CFG_MODEL_MAX  128
#define CFG_PATH_MAX   1024

typedef enum {
    PROVIDER_GEMINI = 0,
    PROVIDER_OPENAI,
    PROVIDER_ANTHROPIC
} ProviderKind;

typedef struct {
    char id[CFG_ID_MAX];
    ProviderKind kind;
    char base_url[CFG_URL_MAX];
    char api_key[CFG_KEY_MAX];
    char model[CFG_MODEL_MAX];
    /* Set when the key came from the environment; it is not written back. */
    int key_from_env;
} ProviderConfig;

/* Load ~/.config/snowfox/ai.conf (or migrate the old key=value file). */
void config_init(void);
void config_shutdown(void);
void config_save(void);

const char *config_dir(void);
const char *config_context_dir(void);

int config_provider_count(void);
ProviderConfig *config_provider_at(int index);
ProviderConfig *config_provider_find(const char *id);
ProviderConfig *config_provider_active(void);
int config_set_active_provider(const char *id);

/* Adds a provider or updates kind/base_url of an existing one. */
int config_add_provider(const char *id, ProviderKind kind, const char *base_url);
int config_remove_provider(const char *id);

const char *provider_kind_name(ProviderKind kind);
ProviderKind provider_kind_parse(const char *s);
const char *provider_default_base(ProviderKind kind);
const char *provider_default_model(ProviderKind kind);

/* Small generic string-list helpers used for active context files. */
int config_get_string_array(const char *key, char ***out);
void config_set_string_array(const char *key, const char **values, int count);

#endif
