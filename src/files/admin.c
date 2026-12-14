/* admin.c : opening folders with elevated permissions.
 *
 * A normal Files window never runs as root. When a folder or an operation is
 * refused for lack of permission, the user can open that folder in a separate
 * "Administrator" window. That window is the same program started through
 * pkexec from a root-owned helper copy:
 *
 *   pkexec /usr/local/libexec/macglass-files-admin --admin \
 *          --admin-env KEY=VALUE ... PATH
 *
 * Only a short whitelist of environment values is accepted from the command
 * line (display socket, theme locations), nothing else. The admin instance
 * has no session bus, no GVfs, no Trash and no D-Bus name, and it is marked
 * with a red "Administrator" badge so it is never confused with a normal
 * window. */
#include "fm.h"

#include <string.h>
#include <unistd.h>

static gboolean admin_mode;

gboolean fm_admin_mode(void)
{
    return admin_mode;
}

static gboolean env_allowed(const char *key)
{
    static const char *const ok[] = { "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "MACGLASS_CONFIG",
                                      "MACGLASS_ICON_THEME", "MACGLASS_USER_DATA", "XDG_CURRENT_DESKTOP", NULL };

    for (int i = 0; ok[i] != NULL; i++)
    {
        if (strcmp(key, ok[i]) == 0)
        {
            return TRUE;
        }
    }
    return FALSE;
}

/* Called first in main(): removes the admin options from argv and prepares the
 * environment, before GTK starts. Only acts when really running as root, so
 * "--admin" in a normal session is harmless. */
void fm_admin_prepare(int *argc, char ***argv)
{
    char **a = *argv;
    int out = 1;
    gboolean flag = FALSE;

    for (int i = 1; i < *argc; i++)
    {
        if (strcmp(a[i], "--admin") == 0)
        {
            flag = TRUE;
        }
        else if (strcmp(a[i], "--admin-env") == 0 && i + 1 < *argc)
        {
            const char *kv = a[++i];
            const char *eq = strchr(kv, '=');

            if (eq != NULL && geteuid() == 0)
            {
                char *key = g_strndup(kv, (gsize)(eq - kv));

                if (env_allowed(key))
                {
                    g_setenv(key, eq + 1, TRUE);
                }
                g_free(key);
            }
        }
        else
        {
            a[out++] = a[i];
        }
    }
    a[out] = NULL;
    *argc = out;
    if (flag && geteuid() == 0)
    {
        admin_mode = TRUE;
        g_unsetenv("DBUS_SESSION_BUS_ADDRESS");
        g_setenv("GIO_USE_VFS", "local", TRUE);
        g_setenv("GSETTINGS_BACKEND", "memory", TRUE);
        g_setenv("GTK_A11Y", "none", TRUE);
        g_setenv("GDK_BACKEND", "wayland", TRUE);
    }
}

/* Root has no icon theme setting: borrow the user's, passed in by the launcher. */
void fm_admin_startup(void)
{
    if (!admin_mode)
    {
        return;
    }
    GtkSettings *s = gtk_settings_get_default();
    const char *theme = g_getenv("MACGLASS_ICON_THEME");
    const char *data = g_getenv("MACGLASS_USER_DATA");

    if (theme != NULL && s != NULL)
    {
        g_object_set(s, "gtk-icon-theme-name", theme, NULL);
    }
    if (data != NULL)
    {
        char *icons = g_build_filename(data, "icons", NULL);

        gtk_icon_theme_add_search_path(gtk_icon_theme_get_for_display(gdk_display_get_default()), icons);
        g_free(icons);
    }
}

/* ------------------------------------------------------------ launching */
static void add_env(GPtrArray *argv, const char *key, const char *value)
{
    if (value != NULL && value[0] != '\0')
    {
        g_ptr_array_add(argv, g_strdup("--admin-env"));
        g_ptr_array_add(argv, g_strdup_printf("%s=%s", key, value));
    }
}

void fm_admin_open(FmWindow *w, GFile *dir)
{
    char *path = dir != NULL ? g_file_get_path(dir) : NULL;

    if (admin_mode)
    {
        fm_toast(w, "This is already an Administrator window");
        g_free(path);
        return;
    }
    if (path == NULL)
    {
        fm_toast(w, "Administrator mode only works on local folders");
        return;
    }
    if (!g_file_test(FM_ADMIN_HELPER, G_FILE_TEST_IS_EXECUTABLE) || g_find_program_in_path("pkexec") == NULL)
    {
        static const char *const btns[] = { "OK", NULL };

        fm_sheet(w, "Administrator mode is not set up",
                 "It needs polkit and the helper that install.sh installs to /usr/local/libexec. "
                 "Run ./install.sh again to set it up.",
                 NULL, FALSE, NULL, btns, -1, NULL, NULL);
        g_free(path);
        return;
    }
    GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
    GtkSettings *s = gtk_settings_get_default();
    char *icons = NULL;
    char *cfg = NULL;

    if (g_getenv("MACGLASS_CONFIG") == NULL)
    {
        cfg = g_build_filename(g_get_user_config_dir(), "macglass", NULL);
    }
    if (s != NULL)
    {
        g_object_get(s, "gtk-icon-theme-name", &icons, NULL);
    }
    g_ptr_array_add(argv, g_strdup("pkexec"));
    g_ptr_array_add(argv, g_strdup(FM_ADMIN_HELPER));
    g_ptr_array_add(argv, g_strdup("--admin"));
    add_env(argv, "WAYLAND_DISPLAY", g_getenv("WAYLAND_DISPLAY"));
    add_env(argv, "XDG_RUNTIME_DIR", g_get_user_runtime_dir());
    add_env(argv, "MACGLASS_CONFIG", cfg != NULL ? cfg : g_getenv("MACGLASS_CONFIG"));
    add_env(argv, "MACGLASS_ICON_THEME", icons);
    add_env(argv, "MACGLASS_USER_DATA", g_get_user_data_dir());
    add_env(argv, "XDG_CURRENT_DESKTOP", g_getenv("XDG_CURRENT_DESKTOP"));
    g_ptr_array_add(argv, g_strdup(path));
    g_ptr_array_add(argv, NULL);

    GError *err = NULL;
    GSubprocess *sp = g_subprocess_newv((const char *const *)argv->pdata, G_SUBPROCESS_FLAGS_NONE, &err);

    if (sp == NULL)
    {
        fm_toast(w, err != NULL ? err->message : "Could not start Administrator mode");
        g_clear_error(&err);
    }
    else
    {
        fm_toast(w, "Waiting for authentication...");
        g_object_unref(sp); /* reaped by GLib; the admin window lives on its own */
    }
    g_ptr_array_free(argv, TRUE);
    g_free(icons);
    g_free(cfg);
    g_free(path);
}

/* ------------------------------------------------------------ offers */
typedef struct
{
    FmWindow *w;
    GFile *dir;
} Offer;

static void on_offer(int button, const char *text, gboolean checked, gpointer data)
{
    Offer *o = data;

    if (button == 1 && g_list_find(fm_windows(), o->w) != NULL)
    {
        fm_admin_open(o->w, o->dir);
    }
    g_object_unref(o->dir);
    g_free(o);
}

/* Something failed with "permission denied" in DIR: say so, and offer to
 * continue as Administrator. */
void fm_admin_offer(FmWindow *w, GFile *dir, const char *message)
{
    static const char *const btns[] = { "Not Now", "Open as Administrator", NULL };

    if (admin_mode || dir == NULL || !g_file_is_native(dir))
    {
        fm_toast(w, message);
        return;
    }
    Offer *o = g_new0(Offer, 1);
    char *msg = g_strdup_printf("%s\n\nOpen this folder as Administrator to continue there?", message);

    o->w = w;
    o->dir = g_object_ref(dir);
    fm_sheet(w, "Permission denied", msg, NULL, FALSE, NULL, btns, -1, on_offer, o);
    g_free(msg);
}
