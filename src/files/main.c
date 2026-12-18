/* macglass-files : file manager. One resident process; running it again (the
 * key bind, xdg-open, the FileManager1 D-Bus service) opens a window in the
 * running one, so windows appear instantly.
 *
 *   macglass-files [PATH|URI ...]    open a window (several paths = tabs)
 *   macglass-files --select FILE     open the folder and select FILE
 *   macglass-files preload           start resident, no window
 *   macglass-files quit              stop the resident process
 *   macglass-files --admin PATH      as root (started by pkexec, see admin.c)
 */
#include "fm.h"

#include <string.h>

static GtkApplication *the_app;

GtkApplication *fm_app(void)
{
    return the_app;
}

static void open_paths(GList *files, GList *select)
{
    FmWindow *w = fm_window_new(the_app);
    gboolean any = FALSE;

    for (GList *l = files; l != NULL; l = l->next)
    {
        fm_window_open_dir(w, l->data, any);
        any = TRUE;
    }
    for (GList *l = select; l != NULL; l = l->next)
    {
        fm_window_select_in_dir(w, l->data);
        any = TRUE;
    }
    if (!any)
    {
        GFile *home = g_file_new_for_path(fm_admin_mode() ? "/" : g_get_home_dir());

        fm_window_open_dir(w, home, FALSE);
        g_object_unref(home);
    }
    gtk_window_present(fm_window_gtk(w));
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer data)
{
    int argc = 0;
    char **argv = g_application_command_line_get_arguments(cl, &argc);
    const char *cwd = g_application_command_line_get_cwd(cl);
    GList *files = NULL;
    GList *select = NULL;
    gboolean preload = FALSE;
    gboolean select_next = FALSE;

    for (int i = 1; i < argc; i++)
    {
        const char *a = argv[i];

        if (strcmp(a, "quit") == 0 || strcmp(a, "--quit") == 0)
        {
            g_application_quit(app);
            g_strfreev(argv);
            return 0;
        }
        if (strcmp(a, "preload") == 0 || strcmp(a, "--preload") == 0)
        {
            preload = TRUE;
            continue;
        }
        if (strcmp(a, "--select") == 0 || strcmp(a, "-s") == 0)
        {
            select_next = TRUE;
            continue;
        }
        if (a[0] == '-' && a[1] != '\0')
        {
            continue; /* unknown option, ignore */
        }
        GFile *f = g_file_new_for_commandline_arg_and_cwd(a, cwd != NULL ? cwd : g_get_home_dir());

        if (select_next)
        {
            select = g_list_append(select, f);
            select_next = FALSE;
        }
        else
        {
            files = g_list_append(files, f);
        }
    }
    g_strfreev(argv);
    if (!preload || files != NULL || select != NULL)
    {
        open_paths(files, select);
    }
    g_list_free_full(files, g_object_unref);
    g_list_free_full(select, g_object_unref);
    return 0;
}

/* ---------------------------------------------- org.freedesktop.FileManager1 */
static const char fm1_xml[] =
    "<node>"
    "  <interface name='org.freedesktop.FileManager1'>"
    "    <method name='ShowFolders'><arg type='as' name='URIs' direction='in'/>"
    "      <arg type='s' name='StartupId' direction='in'/></method>"
    "    <method name='ShowItems'><arg type='as' name='URIs' direction='in'/>"
    "      <arg type='s' name='StartupId' direction='in'/></method>"
    "    <method name='ShowItemProperties'><arg type='as' name='URIs' direction='in'/>"
    "      <arg type='s' name='StartupId' direction='in'/></method>"
    "  </interface>"
    "</node>";

static void on_fm1_call(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                        const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer data)
{
    char **uris = NULL;
    char *startup = NULL;
    GList *files = NULL;

    g_variant_get(params, "(^ass)", &uris, &startup);
    for (int i = 0; uris != NULL && uris[i] != NULL; i++)
    {
        files = g_list_append(files, g_file_new_for_uri(uris[i]));
    }
    if (files != NULL)
    {
        if (strcmp(method, "ShowFolders") == 0)
        {
            open_paths(files, NULL);
        }
        else
        {
            open_paths(NULL, files);
            if (strcmp(method, "ShowItemProperties") == 0)
            {
                fm_prefs()->info_pane = TRUE;
                fm_window_apply_prefs_all();
            }
        }
    }
    g_list_free_full(files, g_object_unref);
    g_strfreev(uris);
    g_free(startup);
    g_dbus_method_invocation_return_value(inv, NULL);
}

static void on_bus_acquired(GDBusConnection *c, const char *name, gpointer data)
{
    static const GDBusInterfaceVTable vtable = { .method_call = on_fm1_call };
    GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(fm1_xml, NULL);

    if (info != NULL)
    {
        g_dbus_connection_register_object(c, "/org/freedesktop/FileManager1", info->interfaces[0], &vtable, NULL,
                                          NULL, NULL);
        g_dbus_node_info_unref(info);
    }
}

/* ------------------------------------------------------------- startup */
static void on_activate(GApplication *app, gpointer data)
{
    open_paths(NULL, NULL); /* Ctrl+N: a new window */
}

static void on_startup(GApplication *app, gpointer data)
{
    fm_prefs_load();
    mg_style_init("files.css");
    fm_arch_init();
    if (fm_admin_mode())
    {
        fm_admin_startup(); /* no hold, no D-Bus name: closes with its last window */
        return;
    }
    g_application_hold(app);
    g_bus_own_name(G_BUS_TYPE_SESSION, "org.freedesktop.FileManager1", G_BUS_NAME_OWNER_FLAGS_NONE,
                   on_bus_acquired, NULL, NULL, NULL, NULL);
}

int main(int argc, char **argv)
{
    fm_admin_prepare(&argc, &argv);
    the_app = gtk_application_new(FM_APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE |
                                                 (fm_admin_mode() ? G_APPLICATION_NON_UNIQUE : 0));
    g_signal_connect(the_app, "startup", G_CALLBACK(on_startup), NULL);
    g_signal_connect(the_app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(the_app, "command-line", G_CALLBACK(on_command_line), NULL);
    int rc = g_application_run(G_APPLICATION(the_app), argc, argv);

    fm_arch_flush_all(); /* edits made inside archives go in before we exit */
    fm_prefs_save();
    g_object_unref(the_app);
    return rc;
}
