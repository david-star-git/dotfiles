/* serverdlg.c : the Add / Edit Server dialog (an in-window sheet, like the
 * app chooser). Only the fields that matter for the chosen sign-in method
 * are shown. */
#include "fm.h"

#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct
{
    FmWindow *w;
    GtkWidget *back;
    FmServer *edit; /* NULL when adding */
    char *id;

    GtkWidget *title;
    GtkWidget *name, *type, *host, *port, *user, *path, *auth;
    GtkWidget *row_key, *key_dd, *row_gpgauth, *gpgauth_dd, *row_pass, *pass_label, *pass;
    GtkWidget *row_save, *save_dd, *row_pub, *note, *err;
    GtkWidget *remove_btn;

    FmAuth auth_map[5];
    guint n_auth;
    GPtrArray *keyfiles;  /* char*: private key paths; the last list entry is "Other file..." */
    GPtrArray *gpg_keys;  /* every FmGpgKey */
    GPtrArray *auth_keys; /* FmGpgKey* shown in the sign-in key dropdown (borrowed) */
    GPtrArray *enc_keys;  /* FmGpgKey* shown in the save-password dropdown (borrowed) */
    gboolean busy;        /* ignore notify signals while the lists are rebuilt */
    gboolean done;
} Dlg;

static void dlg_free(gpointer p)
{
    Dlg *d = p;

    fm_server_free(d->edit);
    g_free(d->id);
    g_ptr_array_free(d->keyfiles, TRUE);
    g_ptr_array_free(d->gpg_keys, TRUE);
    g_ptr_array_free(d->auth_keys, TRUE);
    g_ptr_array_free(d->enc_keys, TRUE);
    g_free(d);
}

static void dlg_close(Dlg *d)
{
    if (d->done)
    {
        return;
    }
    d->done = TRUE;
    gtk_overlay_remove_overlay(GTK_OVERLAY(fm_window_overlay(d->w)), d->back);
    FmTab *t = fm_window_current_tab(d->w);

    if (t != NULL)
    {
        fm_tab_grab_focus(t);
    }
}

/* ---------------------------------------------------------------- small helpers */
static GtkWidget *form_row(GtkWidget *form, const char *label, GtkWidget *w, GtkWidget **label_out)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *l = gtk_label_new(label);

    gtk_widget_add_css_class(l, "form-label");
    gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
    gtk_widget_set_size_request(l, 104, -1);
    gtk_widget_set_hexpand(w, TRUE);
    gtk_box_append(GTK_BOX(row), l);
    gtk_box_append(GTK_BOX(row), w);
    gtk_box_append(GTK_BOX(form), row);
    if (label_out != NULL)
    {
        *label_out = l;
    }
    return row;
}

static GtkWidget *entry_new(const char *placeholder)
{
    GtkWidget *e = gtk_entry_new();

    gtk_widget_add_css_class(e, "sheet-entry");
    if (placeholder != NULL)
    {
        gtk_entry_set_placeholder_text(GTK_ENTRY(e), placeholder);
    }
    return e;
}

static GtkWidget *dropdown_new(void)
{
    GtkWidget *dd = gtk_drop_down_new(NULL, NULL);

    gtk_widget_add_css_class(dd, "form-dropdown");
    return dd;
}

static void set_strings(GtkWidget *dd, const char *const *items)
{
    gtk_drop_down_set_model(GTK_DROP_DOWN(dd), G_LIST_MODEL(gtk_string_list_new(items)));
}

static char *trimmed(GtkWidget *e)
{
    char *t = g_strdup(gtk_editable_get_text(GTK_EDITABLE(e)));

    g_strstrip(t);
    return t;
}

static void show_error(Dlg *d, const char *msg)
{
    gtk_label_set_text(GTK_LABEL(d->err), msg != NULL ? msg : "");
    gtk_widget_set_visible(d->err, msg != NULL);
}

static FmProto cur_proto(Dlg *d)
{
    return gtk_drop_down_get_selected(GTK_DROP_DOWN(d->type)) == 1 ? FM_PROTO_FTP : FM_PROTO_SFTP;
}

static FmAuth cur_auth(Dlg *d)
{
    guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(d->auth));

    return i < d->n_auth ? d->auth_map[i] : FM_AUTH_DEFAULT;
}

/* ---------------------------------------------------------------- key files */
static gboolean looks_like_private_key(const char *path)
{
    char *text = NULL;
    gsize len = 0;
    gboolean yes = FALSE;
    GStatBuf st;

    if (g_stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 64 * 1024)
    {
        return FALSE;
    }
    if (g_file_get_contents(path, &text, &len, NULL))
    {
        yes = strstr(text, "PRIVATE KEY") != NULL;
        g_free(text);
    }
    return yes;
}

static char *pretty_path(const char *p)
{
    const char *h = g_get_home_dir();
    size_t n = strlen(h);

    if (strncmp(p, h, n) == 0 && p[n] == '/')
    {
        return g_strdup_printf("~%s", p + n);
    }
    return g_strdup(p);
}

static void rebuild_keyfiles(Dlg *d, const char *select_path)
{
    GPtrArray *labels = g_ptr_array_new_with_free_func(g_free);
    guint sel = 0;

    d->busy = TRUE;
    for (guint i = 0; i < d->keyfiles->len; i++)
    {
        g_ptr_array_add(labels, pretty_path(g_ptr_array_index(d->keyfiles, i)));
        if (select_path != NULL && strcmp(g_ptr_array_index(d->keyfiles, i), select_path) == 0)
        {
            sel = i;
        }
    }
    g_ptr_array_add(labels, g_strdup("Other file..."));
    g_ptr_array_add(labels, NULL);
    set_strings(d->key_dd, (const char *const *)labels->pdata);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(d->key_dd), sel);
    g_ptr_array_free(labels, TRUE);
    d->busy = FALSE;
}

static gint cmp_path(gconstpointer a, gconstpointer b)
{
    return g_ascii_strcasecmp(*(char *const *)a, *(char *const *)b);
}

static void scan_ssh_dir(Dlg *d)
{
    char *dir = g_build_filename(g_get_home_dir(), ".ssh", NULL);
    GDir *gd = g_dir_open(dir, 0, NULL);
    GPtrArray *found = g_ptr_array_new();

    if (gd != NULL)
    {
        const char *n;

        while ((n = g_dir_read_name(gd)) != NULL)
        {
            if (g_str_has_suffix(n, ".pub") || g_str_has_prefix(n, "known_hosts") ||
                g_str_has_prefix(n, "authorized_keys") || strcmp(n, "config") == 0)
            {
                continue;
            }
            char *p = g_build_filename(dir, n, NULL);

            if (looks_like_private_key(p))
            {
                g_ptr_array_add(found, p);
            }
            else
            {
                g_free(p);
            }
        }
        g_dir_close(gd);
    }
    g_ptr_array_sort(found, cmp_path);
    for (guint i = 0; i < found->len; i++)
    {
        g_ptr_array_add(d->keyfiles, found->pdata[i]); /* ownership moves */
    }
    g_ptr_array_free(found, TRUE);
    g_free(dir);
}

static void key_file_chosen(GObject *src, GAsyncResult *res, gpointer data)
{
    Dlg *d = data;
    GFile *f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, NULL);
    char *path = f != NULL ? g_file_get_path(f) : NULL;

    if (d->done)
    {
        g_free(path);
        g_clear_object(&f);
        return;
    }
    if (path != NULL)
    {
        gboolean have = FALSE;

        for (guint i = 0; i < d->keyfiles->len; i++)
        {
            have = have || strcmp(g_ptr_array_index(d->keyfiles, i), path) == 0;
        }
        if (!have)
        {
            g_ptr_array_add(d->keyfiles, g_strdup(path));
        }
    }
    rebuild_keyfiles(d, path);
    g_free(path);
    g_clear_object(&f);
}

static void on_key_selected(GObject *dd, GParamSpec *ps, gpointer data)
{
    Dlg *d = data;
    guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(d->key_dd));

    if (d->busy || sel != d->keyfiles->len)
    {
        return;
    }
    /* "Other file..." */
    GtkFileDialog *fd = gtk_file_dialog_new();
    char *ssh = g_build_filename(g_get_home_dir(), ".ssh", NULL);
    GFile *init = g_file_new_for_path(g_file_test(ssh, G_FILE_TEST_IS_DIR) ? ssh : g_get_home_dir());

    gtk_file_dialog_set_title(fd, "Choose a private key");
    gtk_file_dialog_set_initial_folder(fd, init);
    gtk_file_dialog_open(fd, fm_window_gtk(d->w), NULL, key_file_chosen, d);
    g_object_unref(init);
    g_object_unref(fd);
    g_free(ssh);
    rebuild_keyfiles(d, NULL); /* back to a real choice until the dialog answers */
}

static char *selected_keyfile(Dlg *d)
{
    guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(d->key_dd));

    return sel < d->keyfiles->len ? g_strdup(g_ptr_array_index(d->keyfiles, sel)) : NULL;
}

/* ---------------------------------------------------------------- gpg lists */
static void fill_gpg(Dlg *d, const char *auth_fpr, const char *enc_fpr)
{
    GPtrArray *al = g_ptr_array_new_with_free_func(g_free);
    GPtrArray *el = g_ptr_array_new_with_free_func(g_free);
    guint asel = 0, esel = 0;

    g_ptr_array_set_size(d->auth_keys, 0);
    g_ptr_array_set_size(d->enc_keys, 0);
    g_ptr_array_add(el, g_strdup("Don't save (ask each time)"));
    for (guint i = 0; i < d->gpg_keys->len; i++)
    {
        FmGpgKey *k = g_ptr_array_index(d->gpg_keys, i);
        char *lab = fm_gpg_key_label(k);

        if (k->can_auth)
        {
            if (auth_fpr != NULL && strcmp(auth_fpr, k->fpr) == 0)
            {
                asel = d->auth_keys->len;
            }
            g_ptr_array_add(d->auth_keys, k);
            g_ptr_array_add(al, g_strdup(lab));
        }
        if (k->can_enc)
        {
            if (enc_fpr != NULL && strcmp(enc_fpr, k->fpr) == 0)
            {
                esel = d->enc_keys->len + 1;
            }
            g_ptr_array_add(d->enc_keys, k);
            g_ptr_array_add(el, g_strdup(lab));
        }
        g_free(lab);
    }
    g_ptr_array_add(al, NULL);
    g_ptr_array_add(el, NULL);
    d->busy = TRUE;
    set_strings(d->gpgauth_dd, (const char *const *)al->pdata);
    set_strings(d->save_dd, (const char *const *)el->pdata);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(d->gpgauth_dd), asel);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(d->save_dd), esel);
    d->busy = FALSE;
    g_ptr_array_free(al, TRUE);
    g_ptr_array_free(el, TRUE);
}

/* ---------------------------------------------------------------- visibility */
static void update_rows(Dlg *d)
{
    FmProto proto = cur_proto(d);
    FmAuth a = cur_auth(d);
    gboolean secret = a == FM_AUTH_PASSWORD || a == FM_AUTH_KEYFILE;
    char *note = NULL;

    gtk_widget_set_visible(d->row_key, a == FM_AUTH_KEYFILE);
    gtk_widget_set_visible(d->row_gpgauth, a == FM_AUTH_GPGAGENT);
    gtk_widget_set_visible(d->row_pass, secret);
    gtk_widget_set_visible(d->row_save, secret);
    gtk_widget_set_visible(d->row_pub, a == FM_AUTH_KEYFILE || a == FM_AUTH_GPGAGENT);
    gtk_widget_set_sensitive(d->pass, TRUE);
    gtk_label_set_text(GTK_LABEL(d->pass_label), a == FM_AUTH_KEYFILE ? "Key passphrase" : "Password");
    gtk_entry_set_placeholder_text(
        GTK_ENTRY(d->pass), (d->edit != NULL && d->edit->has_secret) ? "Saved. Type to replace it" : "Leave empty to ask on connect");
    gtk_entry_set_placeholder_text(GTK_ENTRY(d->port), proto == FM_PROTO_FTP ? "21" : "22");
    gtk_widget_set_sensitive(d->gpgauth_dd, d->auth_keys->len > 0);

    switch (a)
    {
    case FM_AUTH_DEFAULT:
        note = g_strdup("Signs in like the ssh command does: your ssh-agent and the keys in ~/.ssh.");
        break;
    case FM_AUTH_KEYFILE:
        note = g_strdup("Pick the private key file. If it has a passphrase you can save it encrypted, or be asked on connect.");
        break;
    case FM_AUTH_GPGAGENT:
        if (!fm_gpg_available())
        {
            note = g_strdup("gpg is not installed.");
        }
        else if (d->auth_keys->len == 0)
        {
            note = g_strdup("No GPG key with an authentication subkey was found. Add one with: "
                            "gpg --quick-add-key <fingerprint> ed25519 auth");
        }
        else
        {
            char *hint = fm_gpg_ssh_hint();

            note = hint != NULL ? hint : g_strdup("The key stays in gpg-agent (smartcards and passphrase prompts work as usual).");
        }
        break;
    case FM_AUTH_PASSWORD:
        if (proto == FM_PROTO_FTP)
        {
            note = g_strdup("FTP sends the password unencrypted. Use SFTP when the server offers it.");
        }
        else if (!fm_gpg_available())
        {
            note = g_strdup("Install gnupg to save passwords. Until then you are asked on each connect.");
        }
        else
        {
            note = g_strdup("Saved passwords are encrypted with the GPG key you pick. Nothing is stored in plain text.");
        }
        break;
    case FM_AUTH_ANON:
        note = g_strdup("Anonymous FTP: no user name or password. FTP is not encrypted.");
        break;
    }
    if (proto == FM_PROTO_SFTP && d->edit != NULL && a != FM_AUTH_ANON)
    {
        char *more = g_strdup_printf("%s\nIn a terminal this server is: ssh macglass-%s", note, d->edit->id);

        g_free(note);
        note = more;
    }
    gtk_label_set_text(GTK_LABEL(d->note), note);
    g_free(note);
    gtk_widget_set_sensitive(d->user, a != FM_AUTH_ANON);
}

static void on_type_changed(GObject *o, GParamSpec *ps, gpointer data)
{
    Dlg *d = data;
    FmProto p = cur_proto(d);
    const char *names[6];
    guint n = 0;
    FmAuth prev = cur_auth(d);

    if (d->busy)
    {
        return;
    }
    d->n_auth = 0;
    if (p == FM_PROTO_SFTP)
    {
        names[n++] = "SSH agent or default keys";
        d->auth_map[d->n_auth++] = FM_AUTH_DEFAULT;
        names[n++] = "Private key file";
        d->auth_map[d->n_auth++] = FM_AUTH_KEYFILE;
        names[n++] = "GPG key (gpg-agent)";
        d->auth_map[d->n_auth++] = FM_AUTH_GPGAGENT;
        names[n++] = "Password";
        d->auth_map[d->n_auth++] = FM_AUTH_PASSWORD;
    }
    else
    {
        names[n++] = "Password";
        d->auth_map[d->n_auth++] = FM_AUTH_PASSWORD;
        names[n++] = "Anonymous";
        d->auth_map[d->n_auth++] = FM_AUTH_ANON;
    }
    names[n] = NULL;
    d->busy = TRUE;
    set_strings(d->auth, names);
    for (guint i = 0; i < d->n_auth; i++)
    {
        if (d->auth_map[i] == prev)
        {
            gtk_drop_down_set_selected(GTK_DROP_DOWN(d->auth), i);
        }
    }
    d->busy = FALSE;
    update_rows(d);
}

static void on_auth_changed(GObject *o, GParamSpec *ps, gpointer data)
{
    Dlg *d = data;

    if (!d->busy)
    {
        update_rows(d);
    }
}

/* ---------------------------------------------------------------- collect and save */
static FmServer *collect(Dlg *d, char **secret_out, gboolean *clear_secret, char **err)
{
    FmServer *s = g_new0(FmServer, 1);
    char *port = trimmed(d->port);
    FmAuth a = cur_auth(d);

    s->id = g_strdup(d->id);
    s->proto = cur_proto(d);
    s->host = trimmed(d->host);
    s->user = trimmed(d->user);
    s->path = trimmed(d->path);
    s->name = trimmed(d->name);
    s->auth = a;
    s->port = port[0] != '\0' ? atoi(port) : 0;
    if (s->host[0] == '\0')
    {
        *err = g_strdup("Enter the server address.");
        goto fail;
    }
    if (strpbrk(s->host, " /@\t") != NULL)
    {
        *err = g_strdup("The address is just the host name, like example.com or 192.168.1.20.");
        goto fail;
    }
    if (port[0] != '\0' && (s->port < 1 || s->port > 65535))
    {
        *err = g_strdup("The port must be a number between 1 and 65535.");
        goto fail;
    }
    if (s->name[0] == '\0')
    {
        g_free(s->name);
        s->name = g_strdup(s->host);
    }
    if (s->user[0] == '\0')
    {
        g_free(s->user);
        s->user = NULL;
    }
    if (s->path[0] == '\0')
    {
        g_free(s->path);
        s->path = NULL;
    }
    if (a == FM_AUTH_KEYFILE)
    {
        s->keyfile = selected_keyfile(d);
        if (s->keyfile == NULL)
        {
            *err = g_strdup("Choose a private key file.");
            goto fail;
        }
    }
    if (a == FM_AUTH_GPGAGENT)
    {
        guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(d->gpgauth_dd));

        if (i >= d->auth_keys->len)
        {
            *err = g_strdup("No GPG key with an authentication subkey is available.");
            goto fail;
        }
        s->gpg_auth = g_strdup(((FmGpgKey *)g_ptr_array_index(d->auth_keys, i))->fpr);
    }
    *secret_out = NULL;
    *clear_secret = FALSE;
    if (a == FM_AUTH_PASSWORD || a == FM_AUTH_KEYFILE)
    {
        guint si = gtk_drop_down_get_selected(GTK_DROP_DOWN(d->save_dd));
        const char *typed = gtk_editable_get_text(GTK_EDITABLE(d->pass));

        if (si == 0 || si > d->enc_keys->len)
        {
            *clear_secret = TRUE; /* not saving: forget anything saved earlier */
        }
        else
        {
            s->gpg_pass = g_strdup(((FmGpgKey *)g_ptr_array_index(d->enc_keys, si - 1))->fpr);
            if (typed[0] != '\0')
            {
                *secret_out = g_strdup(typed);
            }
            else if (d->edit != NULL && d->edit->has_secret && d->edit->gpg_pass != NULL &&
                     strcmp(d->edit->gpg_pass, s->gpg_pass) != 0)
            {
                *err = g_strdup("Type the password again to encrypt it with the other key.");
                goto fail;
            }
        }
    }
    else
    {
        *clear_secret = TRUE;
    }
    g_free(port);
    return s;
fail:
    g_free(port);
    fm_server_free(s);
    return NULL;
}

static gboolean do_save(Dlg *d, gboolean connect)
{
    char *err = NULL;
    char *secret = NULL;
    gboolean clear = FALSE;
    FmServer *s = collect(d, &secret, &clear, &err);

    if (s == NULL)
    {
        show_error(d, err);
        g_free(err);
        return FALSE;
    }
    if (!fm_server_store(s, secret, clear, &err))
    {
        show_error(d, err);
        g_free(err);
        if (secret != NULL)
        {
            memset(secret, 0, strlen(secret));
        }
        g_free(secret);
        fm_server_free(s);
        return FALSE;
    }
    if (secret != NULL)
    {
        memset(secret, 0, strlen(secret));
    }
    g_free(secret);
    FmWindow *w = d->w;
    char *id = g_strdup(s->id);

    fm_server_free(s);
    dlg_close(d);
    if (connect)
    {
        fm_server_connect(w, id, FALSE);
    }
    g_free(id);
    return TRUE;
}

static void on_save(GtkButton *b, gpointer data)
{
    do_save(data, FALSE);
}

static void on_connect(GtkButton *b, gpointer data)
{
    do_save(data, TRUE);
}

static void on_entry_activate(GtkEntry *e, gpointer data)
{
    do_save(data, TRUE);
}

static void on_cancel(GtkButton *b, gpointer data)
{
    dlg_close(data);
}

static void on_remove_answer(int button, const char *text, gboolean checked, gpointer data)
{
    char *id = data;

    if (button == 1)
    {
        fm_server_delete(id);
    }
    g_free(id);
}

static void on_remove(GtkButton *b, gpointer data)
{
    Dlg *d = data;
    static const char *const btns[] = { "Cancel", "Remove", NULL };
    FmWindow *w = d->w;
    char *id = g_strdup(d->id);
    char *title = g_strdup_printf("Remove \"%s\"?", d->edit->name);

    dlg_close(d);
    fm_sheet(w, title, "The saved login and its encrypted password are deleted. Files on the server are not touched.",
             NULL, FALSE, NULL, btns, 1, on_remove_answer, id);
    g_free(title);
}

static void on_copy_pub(GtkButton *b, gpointer data)
{
    Dlg *d = data;
    char *err = NULL;
    char *secret = NULL;
    gboolean clear = FALSE;
    FmServer *s = collect(d, &secret, &clear, &err);

    g_free(secret);
    if (s == NULL)
    {
        show_error(d, err);
        g_free(err);
        return;
    }
    char *pub = fm_server_public_key(s);

    if (pub != NULL)
    {
        gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(b)), pub);
        show_error(d, NULL);
        fm_toast(d->w, "Public key copied. Add it to ~/.ssh/authorized_keys on the server.");
        g_free(pub);
    }
    else
    {
        show_error(d, "Could not read the public key. For a key file, a .pub file next to it is needed.");
    }
    fm_server_free(s);
}

static gboolean on_dlg_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType m, gpointer data)
{
    if (keyval == GDK_KEY_Escape)
    {
        dlg_close(data);
        return TRUE;
    }
    return FALSE;
}

static void on_dlg_map(GtkWidget *back, gpointer data)
{
    Dlg *d = data;

    gtk_widget_grab_focus(d->edit == NULL ? d->name : d->host);
}

/* ---------------------------------------------------------------- build */
void fm_server_dialog(FmWindow *w, const char *id)
{
    Dlg *d = g_new0(Dlg, 1);
    GtkWidget *back = gtk_overlay_new();
    GtkWidget *dim = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);

    d->w = w;
    d->back = back;
    d->edit = id != NULL ? fm_server_get(id) : NULL;
    d->id = d->edit != NULL ? g_strdup(d->edit->id) : fm_server_new_id();
    d->keyfiles = g_ptr_array_new_with_free_func(g_free);
    d->auth_keys = g_ptr_array_new();
    d->enc_keys = g_ptr_array_new();
    d->gpg_keys = fm_gpg_keys();
    g_object_set_data_full(G_OBJECT(back), "fm-server-dlg", d, dlg_free);

    gtk_widget_add_css_class(dim, "sheet-backdrop");
    gtk_overlay_set_child(GTK_OVERLAY(back), dim);
    gtk_widget_add_css_class(back, "sheet-root");
    gtk_widget_add_css_class(card, "sheet");
    gtk_widget_set_halign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(card, GTK_ALIGN_START);
    gtk_widget_set_margin_top(card, 40);
    gtk_widget_set_size_request(card, 500, -1);

    d->title = gtk_label_new(d->edit != NULL ? "Edit Server" : "Connect to Server");
    gtk_widget_add_css_class(d->title, "sheet-title");
    gtk_box_append(GTK_BOX(card), d->title);

    d->name = entry_new("Shown in the sidebar, e.g. Web server");
    form_row(form, "Name", d->name, NULL);
    d->type = dropdown_new();
    {
        const char *t[] = { "SFTP (over SSH)", "FTP", NULL };

        set_strings(d->type, t);
    }
    form_row(form, "Type", d->type, NULL);

    GtkWidget *hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

    d->host = entry_new("example.com or 192.168.1.20");
    gtk_widget_set_hexpand(d->host, TRUE);
    d->port = entry_new("22");
    gtk_editable_set_max_width_chars(GTK_EDITABLE(d->port), 6);
    gtk_editable_set_width_chars(GTK_EDITABLE(d->port), 6);
    gtk_widget_set_hexpand(d->port, FALSE);
    gtk_box_append(GTK_BOX(hb), d->host);
    gtk_box_append(GTK_BOX(hb), d->port);
    form_row(form, "Address", hb, NULL);
    d->user = entry_new(NULL);
    form_row(form, "User", d->user, NULL);
    d->path = entry_new("Optional, e.g. /var/www");
    form_row(form, "Start folder", d->path, NULL);
    d->auth = dropdown_new();
    form_row(form, "Sign in with", d->auth, NULL);

    /* key file */
    scan_ssh_dir(d);
    d->key_dd = dropdown_new();
    d->row_key = form_row(form, "Key file", d->key_dd, NULL);
    /* gpg auth key */
    d->gpgauth_dd = dropdown_new();
    d->row_gpgauth = form_row(form, "GPG key", d->gpgauth_dd, NULL);
    /* secret */
    d->pass = entry_new(NULL);
    gtk_entry_set_visibility(GTK_ENTRY(d->pass), FALSE);
    gtk_entry_set_input_purpose(GTK_ENTRY(d->pass), GTK_INPUT_PURPOSE_PASSWORD);
    d->row_pass = form_row(form, "Password", d->pass, &d->pass_label);
    d->save_dd = dropdown_new();
    d->row_save = form_row(form, "Encrypt with", d->save_dd, NULL);
    /* public key */
    GtkWidget *pb = gtk_button_new_with_label("Copy public key");

    gtk_widget_add_css_class(pb, "sheet-btn");
    gtk_widget_set_halign(pb, GTK_ALIGN_START);
    g_signal_connect(pb, "clicked", G_CALLBACK(on_copy_pub), d);
    d->row_pub = form_row(form, "Server access", pb, NULL);

    d->note = gtk_label_new("");
    gtk_widget_add_css_class(d->note, "sheet-msg");
    gtk_label_set_wrap(GTK_LABEL(d->note), TRUE);
    gtk_label_set_xalign(GTK_LABEL(d->note), 0.0f);
    gtk_label_set_width_chars(GTK_LABEL(d->note), 52);
    gtk_label_set_max_width_chars(GTK_LABEL(d->note), 56);
    gtk_box_append(GTK_BOX(form), d->note);

    GtkWidget *sw = gtk_scrolled_window_new();

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), form);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sw), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), 520);
    gtk_box_append(GTK_BOX(card), sw);

    d->err = gtk_label_new("");
    gtk_widget_add_css_class(d->err, "form-error");
    gtk_label_set_wrap(GTK_LABEL(d->err), TRUE);
    gtk_label_set_xalign(GTK_LABEL(d->err), 0.0f);
    gtk_widget_set_visible(d->err, FALSE);
    gtk_box_append(GTK_BOX(card), d->err);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *cancel = gtk_button_new_with_label("Cancel");
    GtkWidget *save = gtk_button_new_with_label("Save");
    GtkWidget *conn = gtk_button_new_with_label("Connect");

    gtk_widget_add_css_class(cancel, "sheet-btn");
    gtk_widget_add_css_class(save, "sheet-btn");
    gtk_widget_add_css_class(conn, "sheet-btn");
    gtk_widget_add_css_class(conn, "default");
    if (d->edit != NULL)
    {
        d->remove_btn = gtk_button_new_with_label("Remove");
        gtk_widget_add_css_class(d->remove_btn, "sheet-btn");
        gtk_widget_add_css_class(d->remove_btn, "destructive");
        g_signal_connect(d->remove_btn, "clicked", G_CALLBACK(on_remove), d);
        gtk_box_append(GTK_BOX(row), d->remove_btn);
    }
    GtkWidget *sp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    gtk_widget_set_hexpand(sp, TRUE);
    gtk_box_append(GTK_BOX(row), sp);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel), d);
    g_signal_connect(save, "clicked", G_CALLBACK(on_save), d);
    g_signal_connect(conn, "clicked", G_CALLBACK(on_connect), d);
    gtk_box_append(GTK_BOX(row), cancel);
    gtk_box_append(GTK_BOX(row), save);
    gtk_box_append(GTK_BOX(row), conn);
    gtk_widget_set_margin_top(row, 4);
    gtk_box_append(GTK_BOX(card), row);
    gtk_overlay_add_overlay(GTK_OVERLAY(back), card);

    /* initial values */
    FmServer *e = d->edit;

    d->busy = TRUE;
    gtk_drop_down_set_selected(GTK_DROP_DOWN(d->type), e != NULL && e->proto == FM_PROTO_FTP ? 1 : 0);
    d->busy = FALSE;
    g_signal_connect(d->type, "notify::selected", G_CALLBACK(on_type_changed), d);
    g_signal_connect(d->auth, "notify::selected", G_CALLBACK(on_auth_changed), d);
    g_signal_connect(d->key_dd, "notify::selected", G_CALLBACK(on_key_selected), d);
    if (e != NULL && e->keyfile != NULL)
    {
        gboolean have = FALSE;

        for (guint i = 0; i < d->keyfiles->len; i++)
        {
            have = have || strcmp(g_ptr_array_index(d->keyfiles, i), e->keyfile) == 0;
        }
        if (!have)
        {
            g_ptr_array_add(d->keyfiles, g_strdup(e->keyfile));
        }
    }
    rebuild_keyfiles(d, e != NULL ? e->keyfile : NULL);
    fill_gpg(d, e != NULL ? e->gpg_auth : NULL, e != NULL ? e->gpg_pass : NULL);
    on_type_changed(NULL, NULL, d); /* builds the sign-in list */
    if (e != NULL)
    {
        gtk_editable_set_text(GTK_EDITABLE(d->name), e->name);
        gtk_editable_set_text(GTK_EDITABLE(d->host), e->host);
        if (e->port > 0)
        {
            char *p = g_strdup_printf("%d", e->port);

            gtk_editable_set_text(GTK_EDITABLE(d->port), p);
            g_free(p);
        }
        gtk_editable_set_text(GTK_EDITABLE(d->user), e->user != NULL ? e->user : "");
        gtk_editable_set_text(GTK_EDITABLE(d->path), e->path != NULL ? e->path : "");
        d->busy = TRUE;
        for (guint i = 0; i < d->n_auth; i++)
        {
            if (d->auth_map[i] == e->auth)
            {
                gtk_drop_down_set_selected(GTK_DROP_DOWN(d->auth), i);
            }
        }
        d->busy = FALSE;
    }
    else
    {
        gtk_editable_set_text(GTK_EDITABLE(d->user), g_get_user_name());
    }
    update_rows(d);

    GtkWidget *ents[] = { d->name, d->host, d->port, d->user, d->path, d->pass };

    for (guint i = 0; i < G_N_ELEMENTS(ents); i++)
    {
        g_signal_connect(ents[i], "activate", G_CALLBACK(on_entry_activate), d);
    }
    GtkEventController *kc = gtk_event_controller_key_new();

    gtk_event_controller_set_propagation_phase(kc, GTK_PHASE_CAPTURE);
    g_signal_connect(kc, "key-pressed", G_CALLBACK(on_dlg_key), d);
    gtk_widget_add_controller(back, kc);
    fm_trap_focus(back, card);
    g_signal_connect(back, "map", G_CALLBACK(on_dlg_map), d);
    gtk_overlay_add_overlay(GTK_OVERLAY(fm_window_overlay(w)), back);
}
