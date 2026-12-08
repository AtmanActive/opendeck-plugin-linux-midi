/* stdout/stderr are redirected by OpenDeck to
 * ~/.local/share/opendeck/logs/plugins/<uuid>.log (or the Flatpak equivalent). */
#ifndef ODM_LOG_H
#define ODM_LOG_H

#include <stdio.h>

extern int odm_debug; /* set from ODM_DEBUG=1 in the environment */

#define LOG_ERR(...) (fprintf(stderr, "[error] " __VA_ARGS__), fputc('\n', stderr))
#define LOG_INFO(...) (fprintf(stderr, "[info] " __VA_ARGS__), fputc('\n', stderr))
#define LOG_DEBUG(...) (odm_debug ? (fprintf(stderr, "[debug] " __VA_ARGS__), fputc('\n', stderr)) : 0)

#endif
