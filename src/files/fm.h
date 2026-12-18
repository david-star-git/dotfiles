/* fm.h : macglass Files, shared types. One resident process, many windows,
 * each window with tabs. GTK4 and GIO only (no KDE, no libadwaita). */
#ifndef FM_H
#define FM_H

#include <gio/gio.h>
#include <gtk/gtk.h>

#include "../common/mg.h"

#define FM_APP_ID "dev.macglass.Files"
#define FM_ADMIN_HELPER "/usr/local/libexec/macglass-files-admin"

typedef enum
{
    FM_VIEW_LIST,
    FM_VIEW_ICONS,
    FM_VIEW_COLUMNS
} FmView;

typedef enum
{
    FM_SORT_NAME,
    FM_SORT_MODIFIED,
    FM_SORT_SIZE,
    FM_SORT_KIND
} FmSort;

typedef struct
{
    FmView view;
    FmSort sort;
    gboolean ascending;
    gboolean folders_first;
    gboolean show_hidden;
    gboolean info_pane;
    int icon_size; /* icon view: 48..160 */
} FmPrefs;

typedef struct FmWindow FmWindow;
typedef struct FmTab FmTab;
typedef struct FmGit FmGit;

/* ---- prefs.c: ~/.config/macglass/files.conf is read, state is written to
 * ~/.local/state/macglass/files.ini (so the repo config stays clean). */
FmPrefs *fm_prefs(void);
void fm_prefs_load(void);
void fm_prefs_save(void);

/* ---- util.c */
#define FM_ATTRS                                                                              \
    "standard::name,standard::display-name,standard::content-type,standard::fast-content-type," \
    "standard::icon,standard::size,standard::type,standard::is-hidden,standard::is-backup,"     \
    "standard::is-symlink,standard::symlink-target,standard::target-uri,time::modified,"        \
    "time::access,thumbnail::path,thumbnail::is-valid,access::can-write,access::can-delete,"    \
    "access::can-rename,trash::orig-path,trash::deletion-date,unix::mode,owner::user"

char *fm_format_size(gint64 bytes);
char *fm_format_date(GFileInfo *info, const char *attr);
char *fm_kind_text(GFileInfo *info);
GFile *fm_info_file(GFileInfo *info); /* the GFile of a GtkDirectoryList item (borrowed) */
gboolean fm_info_is_dir(GFileInfo *info);
gboolean fm_info_hidden(GFileInfo *info); /* hidden file or backup, also on servers */
gboolean fm_dir_monitorable(GFile *dir);  /* local folders and the trash; servers are not watched */
char *fm_file_path_or_uri(GFile *f); /* path when local, else uri; caller frees */
char *fm_display_path(GFile *f);     /* ~/Documents style */
GFile *fm_file_from_arg(const char *arg);
const char *fm_ckey(GFileInfo *info); /* cached collation key of the display name */
GtkWidget *fm_glyph_button(const char *glyph, const char *tip, const char *css);
void fm_clear_children(GtkWidget *box);
gboolean fm_file_is_archive(GFileInfo *info);
gboolean fm_file_is_image(GFileInfo *info);
gboolean fm_file_is_texty(GFileInfo *info);
gboolean fm_launch_app(GAppInfo *app, GList *files, GError **err);
void fm_toast(FmWindow *w, const char *text);

/* A small popover menu of buttons, shown at x,y inside parent. Strings are
 * copied. sub/n_sub make an item open a second popover (Open With). */
typedef struct FmMenuItem FmMenuItem;
struct FmMenuItem
{
    const char *label;
    const char *hint;     /* shortcut text, right aligned */
    void (*cb)(gpointer);
    gpointer data;
    gboolean disabled;
    gboolean separator;   /* draw a line before this item */
    const FmMenuItem *sub;
    guint n_sub;
    GIcon *icon;          /* optional, borrowed */
};
void fm_menu_popup(GtkWidget *parent, double x, double y, const FmMenuItem *items, guint n);

/* In-window sheet (Mac style): message, optional entry and checkbox, buttons.
 * buttons is NULL-terminated; the last one is the default. cb gets the button
 * index (-1 for Escape), the entry text and the checkbox state. */
typedef void (*FmSheetCb)(int button, const char *text, gboolean checked, gpointer data);
void fm_sheet(FmWindow *w, const char *title, const char *message, const char *entry_initial,
              gboolean select_stem, const char *check_label, const char *const *buttons,
              int destructive, FmSheetCb cb, gpointer data);

void fm_trap_focus(GtkWidget *back, GtkWidget *card); /* keep Tab inside a sheet */
/* Same, with a masked entry (passwords). No initial text. */
void fm_sheet_password(FmWindow *w, const char *title, const char *message, const char *check_label,
                       const char *const *buttons, int destructive, FmSheetCb cb, gpointer data);

/* ---- tab.c */
FmTab *fm_tab_new(FmWindow *w);
GtkWidget *fm_tab_widget(FmTab *t);
FmWindow *fm_tab_window(FmTab *t);
void fm_tab_free(FmTab *t);
void fm_tab_load(FmTab *t, GFile *dir, gboolean push);
void fm_tab_reload(FmTab *t);
void fm_tab_back(FmTab *t);
void fm_tab_forward(FmTab *t);
void fm_tab_up(FmTab *t);
gboolean fm_tab_can_back(FmTab *t);
gboolean fm_tab_can_forward(FmTab *t);
GFile *fm_tab_dir(FmTab *t);
char *fm_tab_title(FmTab *t);
void fm_tab_apply_prefs(FmTab *t); /* view mode, sort, hidden, icon size */
void fm_tab_set_filter(FmTab *t, const char *text);
GList *fm_tab_selected(FmTab *t);       /* GFile*, free with g_list_free_full(l, g_object_unref) */
GList *fm_tab_selected_infos(FmTab *t); /* GFileInfo*, same */
guint fm_tab_n_items(FmTab *t);
gint64 fm_tab_total_size(FmTab *t);
void fm_tab_select_files(FmTab *t, GList *files);
void fm_tab_select_when_loaded(FmTab *t, GList *files); /* after the folder reports them */
void fm_tab_select_all(FmTab *t);
void fm_tab_select_none(FmTab *t);
void fm_tab_move_focus(FmTab *t, int dx, int dy);  /* vim keys */
void fm_tab_jump(FmTab *t, gboolean end);
void fm_tab_grab_focus(FmTab *t);
gboolean fm_tab_loading(FmTab *t);
GFileInfo *fm_tab_info_for(FmTab *t, GFile *f); /* NULL when not in this folder */

gboolean fm_filter_visible(GFileInfo *info, const char *lc_filter);
int fm_sort_compare(gconstpointer a, gconstpointer b, gpointer data);

/* ---- columns.c (Miller columns view) */
GtkWidget *fm_columns_new(FmTab *t);
void fm_columns_set_root(GtkWidget *w, GFile *root);
GList *fm_columns_selected_infos(GtkWidget *w);
void fm_columns_apply_prefs(GtkWidget *w);
void fm_columns_set_filter(GtkWidget *w, const char *text);
void fm_columns_focus(GtkWidget *w);
void fm_columns_move(GtkWidget *w, int dx, int dy);
void fm_columns_select_all(GtkWidget *w);

/* ---- cells.c : shared item widgets (icon, name, badges) and DnD hooks */
GtkWidget *fm_name_cell_new(gboolean big);
void fm_name_cell_bind(GtkWidget *cell, GFileInfo *info, int icon_size, gboolean big, FmGit *git);
void fm_name_cell_unbind(GtkWidget *cell);
void fm_cell_attach_input(GtkWidget *cell, FmTab *t, GtkListItem *item, GtkSelectionModel *sel);

/* ---- ops.c : copy, move, trash, rename, undo (all run in worker threads) */
void fm_ops_transfer(FmWindow *w, GList *files, GFile *dest, gboolean move);
void fm_ops_trash(FmWindow *w, GList *files);
void fm_ops_delete(FmWindow *w, GList *files); /* permanent, asks first */
void fm_ops_rename(FmWindow *w, GFile *file, const char *new_name);
void fm_ops_new_folder(FmWindow *w, GFile *dir, const char *name);
void fm_ops_new_file(FmWindow *w, GFile *dir, const char *name);
void fm_ops_undo(FmWindow *w);
gboolean fm_ops_can_undo(void);
void fm_ops_copy_to_clipboard(GList *files, gboolean cut);
void fm_ops_paste(FmWindow *w, GFile *dest);
gboolean fm_ops_clipboard_has_files(void);
void fm_ops_empty_trash(FmWindow *w);
void fm_ops_restore(FmWindow *w, GList *files);
GtkWidget *fm_ops_progress_widget(void); /* popover content, shown in the toolbar */
void fm_ops_set_notify(void (*changed)(void));
guint fm_ops_active(void);

void fm_ops_select_later(FmWindow *w, GList *files); /* select once the folder lists them */
void fm_ops_rename_many(FmWindow *w, GList *files, const char *pattern);
char *fm_bulk_name(const char *pattern, const char *old, int index);

/* ---- git.c */
typedef void (*FmGitFunc)(gpointer data);
FmGit *fm_git_new(FmGitFunc changed, gpointer data);
void fm_git_free(FmGit *g);
void fm_git_load(FmGit *g, GFile *dir);
gboolean fm_git_badge(FmGit *g, GFileInfo *info, const char **text, const char **css);
const char *fm_git_branch(FmGit *g);
guint fm_git_n_changed(FmGit *g);
void fm_cells_refresh_git(FmGit *g);
void fm_cells_drop_git(FmGit *g);
const char *fm_tab_git_branch(FmTab *t, guint *n_changed);

/* ---- thumbs.c */
typedef void (*FmThumbFunc)(GdkTexture *tex, gpointer data);
gboolean fm_thumb_possible(GFileInfo *info);
guint fm_thumb_get(GFileInfo *info, int px, FmThumbFunc cb, gpointer data); /* 0: none or already delivered */
void fm_thumb_cancel(guint id);

/* ---- preview.c (Quick Look) */
void fm_quicklook_toggle(FmWindow *w);
void fm_quicklook_close(FmWindow *w);
void fm_quicklook_update(FmWindow *w);
gboolean fm_quicklook_active(FmWindow *w);
gboolean fm_quicklook_key(FmWindow *w, guint keyval);
GtkWidget *fm_window_overlay(FmWindow *w);
void fm_window_open_selection(FmWindow *w);

/* ---- info.c (info pane details) */
GtkWidget *fm_info_row(GtkWidget *box, const char *key, const char *value);
void fm_info_single(FmWindow *win, GtkWidget *box, GFileInfo *info);

/* ---- admin.c (elevated permissions) */
gboolean fm_admin_mode(void);
void fm_admin_prepare(int *argc, char ***argv);
void fm_admin_startup(void);
void fm_admin_open(FmWindow *w, GFile *dir);
void fm_admin_offer(FmWindow *w, GFile *dir, const char *message);

/* ---- meta.c (photo metadata) */
void fm_meta_show(FmWindow *w, GFileInfo *info);
void fm_meta_strip(FmWindow *w, GList *files);
gboolean fm_meta_can_strip(GList *infos);
gboolean fm_meta_active(FmWindow *w);
gboolean fm_meta_key(FmWindow *w, guint keyval);
void fm_window_refresh_info(FmWindow *w);

/* ---- chooser.c */
typedef void (*FmAppChosenCb)(GAppInfo *app, gboolean always, gpointer data); /* app NULL: cancelled */
void fm_app_chooser(FmWindow *w, const char *content_type, const char *what, FmAppChosenCb cb, gpointer data);

/* ---- archive.c */
void fm_archive_extract(FmWindow *w, GList *files);
void fm_archive_compress(FmWindow *w, GList *files);

/* ---- archgui.c : archives opened as folders (see arcore.h) */
void fm_arch_init(void);
void fm_arch_startup(FmWindow *w);   /* offers recovery of unsaved edits, once per run */
void fm_arch_flush_all(void);        /* final save, called on quit */
gboolean fm_arch_activate(FmWindow *w, GFile *f, GFileInfo *info, gboolean new_tab); /* TRUE: handled */
void fm_arch_open_file(FmWindow *w, GFile *f, gboolean new_tab);
gboolean fm_arch_stale(FmWindow *w, GFile *dir);  /* TRUE: reopening the archive instead */
gboolean fm_arch_in_archive(GFile *f);
gboolean fm_arch_block(FmWindow *w, GFile *f);    /* TRUE (with a message): inside a read only archive */
gboolean fm_arch_block_list(FmWindow *w, GList *files);
GList *fm_arch_path_chain(GFile *dir);            /* path bar segments, or NULL when not in an archive */
char *fm_arch_title(GFile *dir);
GFile *fm_arch_root_source(GFile *dir);           /* the archive file when dir is its top folder */
char *fm_arch_display_path(GFile *f);
char *fm_arch_status(GFile *dir);

/* ---- dnd (cells.c) */
void fm_dnd_attach_view(GtkWidget *view, FmTab *t); /* drop on empty space */

/* ---- window.c: called by tabs and by the application */
FmWindow *fm_window_new(GtkApplication *app);
void fm_window_open_dir(FmWindow *w, GFile *dir, gboolean new_tab);
void fm_window_select_in_dir(FmWindow *w, GFile *file); /* open parent, select file */
FmTab *fm_window_current_tab(FmWindow *w);
GtkWindow *fm_window_gtk(FmWindow *w);
void fm_window_tab_changed(FmWindow *w, FmTab *t);       /* dir or history changed */
void fm_window_selection_changed(FmWindow *w, FmTab *t);
void fm_window_activate_info(FmWindow *w, FmTab *t, GFileInfo *info, gboolean new_tab);
void fm_window_context_menu(FmWindow *w, FmTab *t, GtkWidget *anchor, double x, double y,
                            gboolean on_item);
void fm_window_status_refresh(FmWindow *w);
void fm_window_apply_prefs_all(void);
GList *fm_windows(void);
void fm_window_reload_remote(void);
gboolean fm_window_uses_path(const char *root); /* a tab shows something at or below root */
void fm_window_launch_default(FmWindow *w, GFile *f);
void fm_window_focus_filter(FmWindow *w);

/* ---- sidebar.c */
void fm_sidebar_add_bookmark(GFile *dir);
GtkWidget *fm_sidebar_new(FmWindow *w);
void fm_sidebar_set_current(GtkWidget *sidebar, GFile *dir);
void fm_sidebar_rebuild_all(void); /* after the saved servers changed */

/* ---- server.c : saved network servers (SFTP and FTP, mounted through GVfs).
 * Settings live in ~/.local/share/macglass/files/ (servers.ini, ssh_config and
 * secrets/<id>.gpg). Saved passwords are encrypted with a GPG key of the user. */
typedef enum
{
    FM_PROTO_SFTP,
    FM_PROTO_FTP
} FmProto;

typedef enum
{
    FM_AUTH_DEFAULT,  /* ssh-agent and ~/.ssh as usual */
    FM_AUTH_KEYFILE,  /* one private key file */
    FM_AUTH_GPGAGENT, /* an authentication subkey held by gpg-agent */
    FM_AUTH_PASSWORD,
    FM_AUTH_ANON
} FmAuth;

typedef struct
{
    char *id;
    char *name;
    FmProto proto;
    char *host;
    int port; /* 0: default */
    char *user;
    char *path; /* start folder, may be empty */
    FmAuth auth;
    char *keyfile;
    char *gpg_auth; /* fingerprint of the GPG key whose auth subkey signs in */
    char *gpg_pass; /* fingerprint of the GPG key that encrypts the saved secret */
    gboolean has_secret;
} FmServer;

typedef struct
{
    char *fpr;
    char *uid;
    char *auth_grip; /* keygrip of the authentication subkey, or NULL */
    gboolean can_enc;
    gboolean can_auth;
} FmGpgKey;

GPtrArray *fm_servers_load(void); /* FmServer*, in saved order */
FmServer *fm_server_get(const char *id);
void fm_server_free(gpointer s);
char *fm_server_new_id(void);
/* secret: text to encrypt with s->gpg_pass (NULL keeps what is saved);
 * clear_secret removes the saved one. Returns FALSE with *err set. */
gboolean fm_server_store(FmServer *s, const char *secret, gboolean clear_secret, char **err);
void fm_server_delete(const char *id);
char *fm_server_uri(const FmServer *s);
char *fm_server_name_for_root(GFile *root); /* sidebar/path bar label, or NULL */
GMount *fm_server_mount(const FmServer *s); /* NULL when not connected */
gboolean fm_server_owns_mount(GMount *m);   /* belongs to a saved server */
void fm_server_connect(FmWindow *w, const char *id, gboolean new_tab);
void fm_server_disconnect(FmWindow *w, const char *id);
char *fm_server_public_key(const FmServer *s); /* line to put in authorized_keys, or NULL */

gboolean fm_gpg_available(void);
GPtrArray *fm_gpg_keys(void); /* FmGpgKey*, secret keys only */
void fm_gpg_key_free(gpointer k);
char *fm_gpg_key_label(const FmGpgKey *k);
char *fm_gpg_ssh_hint(void); /* NULL when gpg-agent can serve ssh keys, else what to do */

/* ---- serverdlg.c */
void fm_server_dialog(FmWindow *w, const char *id); /* NULL id: add a server */

/* ---- main.c */
GtkApplication *fm_app(void);

#endif
