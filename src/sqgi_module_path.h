#pragma once

#include <glib.h>
#include <string.h>

/* Shared by import() and sqgicheck. Callers check existence and free with g_free. */
/* A bundled app resolves modules only within its own share directory.
 * A plain interpreter uses its installation, independent of the CWD. */
static inline char *sqgi_module_root(void)
{
    const char *share = g_getenv("SQGI_APP_SHARE");
    if (share && *share) return g_canonicalize_filename(share, NULL);
#ifdef G_OS_WIN32
    char *prefix = g_win32_get_package_installation_directory_of_module(NULL);
    if (!prefix) return NULL;
    char *dir = g_build_filename(prefix, "share", "sqgi", NULL);
    g_free(prefix);
    return dir;
#elif defined(SQGI_MODULE_DIR) && !defined(__ANDROID__)
    return g_strdup(SQGI_MODULE_DIR);
#else
    return NULL;
#endif
}

/* Resolve bare "name.nut" as <modules>/name/name.nut after local imports.
 * Explicit paths and other extensions never trigger package lookup. */
static inline char *sqgi_module_script_path(const char *name)
{
    size_t len = strlen(name);
    if (len <= 4 || strcmp(name + len - 4, ".nut") || !g_ascii_isalpha(name[0]))
        return NULL;
    for (size_t i = 1; i < len - 4; i++) {
        if (!g_ascii_isalnum(name[i]) && name[i] != '_' && name[i] != '-')
            return NULL;
    }
    char *root = sqgi_module_root();
    if (!root) return NULL;
    char *stem = g_strndup(name, len - 4);
    char *path = g_build_filename(root, stem, name, NULL);
    g_free(stem);
    g_free(root);
    return path;
}
