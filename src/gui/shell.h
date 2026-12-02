#ifndef CP_SHELL_H
#define CP_SHELL_H
#include <wchar.h>
extern const wchar_t *const g_image_exts[];
int shell_register(const wchar_t *exe_path);
int shell_unregister(void);
int shell_is_registered(void);
#endif
