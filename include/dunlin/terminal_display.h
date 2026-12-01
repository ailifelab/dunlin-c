#ifndef DUNLIN_TERMINAL_DISPLAY_H
#define DUNLIN_TERMINAL_DISPLAY_H
#include <stdio.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Host renderer for untrusted UTF-8. Escape TTY control sequences and bidi
 * overrides; preserve normal multilingual text. No input parsing or execution. */
void dc_terminal_display_n(FILE *,const char *,size_t);
void dc_terminal_display(FILE *,const char *);
#ifdef __cplusplus
}
#endif
#endif
