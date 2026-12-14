/* prefs.c : view preferences, remembered between runs. */
#include "fm.h"

static FmPrefs P = {
    .view = FM_VIEW_LIST,
    .sort = FM_SORT_NAME,
    .ascending = TRUE,
    .folders_first = TRUE,
    .show_hidden = FALSE,
    .info_pane = FALSE,
    .icon_size = 96,
};

FmPrefs *fm_prefs(void)
{
    return &P;
}

static char *state_path(void)
{
    return g_build_filename(g_get_user_state_dir(), "macglass", "files.ini", NULL);
}

void fm_prefs_load(void)
{
    char *path = state_path();
    GKeyFile *kf = g_key_file_new();

    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL))
    {
        GError *err = NULL;
        int v;

        v = g_key_file_get_integer(kf, "view", "mode", &err);
        if (err == NULL && v >= FM_VIEW_LIST && v <= FM_VIEW_COLUMNS)
        {
            P.view = (FmView)v;
        }
        g_clear_error(&err);
        v = g_key_file_get_integer(kf, "view", "sort", &err);
        if (err == NULL && v >= FM_SORT_NAME && v <= FM_SORT_KIND)
        {
            P.sort = (FmSort)v;
        }
        g_clear_error(&err);
        v = g_key_file_get_integer(kf, "view", "icon_size", &err);
        if (err == NULL && v >= 48 && v <= 160)
        {
            P.icon_size = v;
        }
        g_clear_error(&err);
        gboolean b;

        b = g_key_file_get_boolean(kf, "view", "ascending", &err);
        if (err == NULL)
        {
            P.ascending = b;
        }
        g_clear_error(&err);
        b = g_key_file_get_boolean(kf, "view", "folders_first", &err);
        if (err == NULL)
        {
            P.folders_first = b;
        }
        g_clear_error(&err);
        b = g_key_file_get_boolean(kf, "view", "show_hidden", &err);
        if (err == NULL)
        {
            P.show_hidden = b;
        }
        g_clear_error(&err);
        b = g_key_file_get_boolean(kf, "view", "info_pane", &err);
        if (err == NULL)
        {
            P.info_pane = b;
        }
        g_clear_error(&err);
    }
    g_key_file_free(kf);
    g_free(path);
}

void fm_prefs_save(void)
{
    char *path = state_path();
    char *dir = g_path_get_dirname(path);
    GKeyFile *kf = g_key_file_new();

    g_key_file_set_integer(kf, "view", "mode", P.view);
    g_key_file_set_integer(kf, "view", "sort", P.sort);
    g_key_file_set_integer(kf, "view", "icon_size", P.icon_size);
    g_key_file_set_boolean(kf, "view", "ascending", P.ascending);
    g_key_file_set_boolean(kf, "view", "folders_first", P.folders_first);
    g_key_file_set_boolean(kf, "view", "show_hidden", P.show_hidden);
    g_key_file_set_boolean(kf, "view", "info_pane", P.info_pane);
    g_mkdir_with_parents(dir, 0700);
    g_key_file_save_to_file(kf, path, NULL);
    g_key_file_free(kf);
    g_free(dir);
    g_free(path);
}
