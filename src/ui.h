#ifndef UI_H
#define UI_H
void ui_init(void);
void ui_loop(const char *api_key);
void ui_cleanup(void);
void ui_append_chat(const char *text);
void ui_set_status(const char *msg);
#endif
