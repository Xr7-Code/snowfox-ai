#ifndef CONFIG_H
#define CONFIG_H

#include <stddef.h>

void config_get_api_key(char *buf, size_t max_len);
void config_save_api_key(const char *key);
void config_get_model(char *buf, size_t max_len);
void config_save_model(const char *model);

#endif
