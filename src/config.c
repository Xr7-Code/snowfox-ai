#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "config.h"

void config_get_api_key(char *buf, size_t max_len) {
    buf[0] = '\0';
    
    // 1. Check environment variable first
    const char *env_key = getenv("GEMINI_API_KEY");
    if (env_key) {
        strncpy(buf, env_key, max_len - 1);
        return;
    }

    // 2. Check config file
    const char *home = getenv("HOME");
    if (!home) return;

    char path[512];
    snprintf(path, sizeof(path), "%s/.config/snowfox/ai.conf", home);
    
    FILE *f = fopen(path, "r");
    if (f) {
        char line[1024];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "api_key", 7) == 0) {
                char *eq = strchr(line, '=');
                if (eq) {
                    eq++; // Skip '='
                    while (*eq == ' ' || *eq == '\t') eq++; // Skip spaces
                    char *end = eq + strlen(eq) - 1;
                    while (end > eq && (*end == '\n' || *end == '\r' || *end == ' ')) *end-- = '\0';
                    strncpy(buf, eq, max_len - 1);
                    break;
                }
            }
        }
        fclose(f);
    }
}

void config_save_api_key(const char *key) {
    const char *home = getenv("HOME");
    if (!home) return;

    char dir[512];
    snprintf(dir, sizeof(dir), "%s/.config/snowfox", home);
    mkdir(dir, 0755); // Ensure dir exists

    char path[512];
    snprintf(path, sizeof(path), "%s/.config/snowfox/ai.conf", home);
    
    // Read existing content to preserve other settings
    char tmp_path[512];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    
    FILE *in = fopen(path, "r");
    FILE *out = fopen(tmp_path, "w");
    if (!out) return;

    int key_written = 0;
    if (in) {
        char line[1024];
        while (fgets(line, sizeof(line), in)) {
            if (strncmp(line, "api_key", 7) == 0) {
                fprintf(out, "api_key = %s\n", key);
                key_written = 1;
            } else {
                fputs(line, out);
            }
        }
        fclose(in);
    }
    
    if (!key_written) {
        fprintf(out, "api_key = %s\n", key);
    }
    fclose(out);
    rename(tmp_path, path);
}
