#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "config.h"

static void get_config_value(const char *key, char *buf, size_t max_len) {
    buf[0] = '\0';
    const char *home = getenv("HOME");
    if (!home) return;

    char path[512];
    snprintf(path, sizeof(path), "%s/.config/snowfox/ai.conf", home);
    
    FILE *f = fopen(path, "r");
    if (f) {
        char line[1024];
        size_t key_len = strlen(key);
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, key, key_len) == 0 && line[key_len] == '=') {
                char *val = line + key_len + 1;
                while (*val == ' ' || *val == '\t') val++;
                char *end = val + strlen(val) - 1;
                while (end > val && (*end == '\n' || *end == '\r' || *end == ' ')) *end-- = '\0';
                strncpy(buf, val, max_len - 1);
                break;
            }
        }
        fclose(f);
    }
}

static void save_config_value(const char *key, const char *value) {
    const char *home = getenv("HOME");
    if (!home) return;

    char dir[512];
    snprintf(dir, sizeof(dir), "%s/.config/snowfox", home);
    mkdir(dir, 0755);

    char path[512];
    snprintf(path, sizeof(path), "%s/.config/snowfox/ai.conf", home);
    
    char tmp_path[512];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    
    FILE *in = fopen(path, "r");
    FILE *out = fopen(tmp_path, "w");
    if (!out) return;

    int found = 0;
    if (in) {
        char line[1024];
        size_t key_len = strlen(key);
        while (fgets(line, sizeof(line), in)) {
            if (strncmp(line, key, key_len) == 0 && line[key_len] == '=') {
                fprintf(out, "%s = %s\n", key, value);
                found = 1;
            } else {
                fputs(line, out);
            }
        }
        fclose(in);
    }
    if (!found) {
        fprintf(out, "%s = %s\n", key, value);
    }
    fclose(out);
    rename(tmp_path, path);
}

void config_get_api_key(char *buf, size_t max_len) {
    const char *env = getenv("GEMINI_API_KEY");
    if (env) {
        strncpy(buf, env, max_len - 1);
        buf[max_len - 1] = '\0';
        return;
    }
    get_config_value("api_key", buf, max_len);
}

void config_save_api_key(const char *key) {
    save_config_value("api_key", key);
}

void config_get_model(char *buf, size_t max_len) {
    get_config_value("model", buf, max_len);
    if (strlen(buf) == 0) {
        // Fallback, falls noch kein Modell ausgewählt wurde
        snprintf(buf, max_len, "gemini-3.5-flash-lite");
    }
}

void config_save_model(const char *model) {
    save_config_value("model", model);
}
