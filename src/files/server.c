/* server.c : saved network servers. SFTP and FTP are mounted through GVfs, so
 * everything that works on local folders (copy, move, rename, drag and drop,
 * previews) works on servers too.
 *
 * SFTP sign-in is done by OpenSSH, so keys work exactly like on the command
 * line. For each server we write a "Host macglass-<id>" block into our own
 * ssh_config (one Include line is added to ~/.ssh/config) and mount
 * sftp://macglass-<id>/. Saved passwords and key passphrases are encrypted
 * with a GPG key chosen by the user and only decrypted when connecting. */
#include "fm.h"

#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------------------------------------------------------------- paths */
static char *data_dir(void)
{
    return g_build_filename(g_get_user_data_dir(), "macglass", "files", NULL);
}

static char *servers_path(void)
{
    char *d = data_dir();
    char *p = g_build_filename(d, "servers.ini", NULL);

    g_free(d);
    return p;
}

static char *ssh_config_path(void)
{
    char *d = data_dir();
    char *p = g_build_filename(d, "ssh_config", NULL);

    g_free(d);
    return p;
}

static char *secret_path(const char *id)
{
    char *d = data_dir();
    char *name = g_strdup_printf("%s.gpg", id);
    char *p = g_build_filename(d, "secrets", name, NULL);

    g_free(name);
    g_free(d);
    return p;
}

static void wipe_free(char *s)
{
    if (s != NULL)
    {
        volatile char *v = s;

        for (gsize i = 0; s[i] != '\0'; i++)
        {
            v[i] = 0;
        }
        g_free(s);
    }
}

/* ---------------------------------------------------------------- struct */
void fm_server_free(gpointer p)
{
    FmServer *s = p;

    if (s == NULL)
    {
        return;
    }
    g_free(s->id);
    g_free(s->name);
    g_free(s->host);
    g_free(s->user);
    g_free(s->path);
    g_free(s->keyfile);
    g_free(s->gpg_auth);
    g_free(s->gpg_pass);
    g_free(s);
}

char *fm_server_new_id(void)
{
    return g_strdup_printf("%08x", g_random_int());
}

static char *kf_str(GKeyFile *kf, const char *g, const char *k)
{
    char *v = g_key_file_get_string(kf, g, k, NULL);

    if (v != NULL && v[0] == '\0')
    {
        g_free(v);
        return NULL;
    }
    return v;
}

static FmServer *server_from_group(GKeyFile *kf, const char *id)
{
    FmServer *s = g_new0(FmServer, 1);
    char *proto = kf_str(kf, id, "proto");
    char *auth = kf_str(kf, id, "auth");

    s->id = g_strdup(id);
    s->name = kf_str(kf, id, "name");
    s->host = kf_str(kf, id, "host");
    s->user = kf_str(kf, id, "user");
    s->path = kf_str(kf, id, "path");
    s->keyfile = kf_str(kf, id, "keyfile");
    s->gpg_auth = kf_str(kf, id, "gpg_auth");
    s->gpg_pass = kf_str(kf, id, "gpg_pass");
    s->port = g_key_file_get_integer(kf, id, "port", NULL);
    s->proto = (proto != NULL && strcmp(proto, "ftp") == 0) ? FM_PROTO_FTP : FM_PROTO_SFTP;
    s->auth = FM_AUTH_DEFAULT;
    if (auth != NULL)
    {
        if (strcmp(auth, "key") == 0)
        {
            s->auth = FM_AUTH_KEYFILE;
        }
        else if (strcmp(auth, "gpg") == 0)
        {
            s->auth = FM_AUTH_GPGAGENT;
        }
        else if (strcmp(auth, "password") == 0)
        {
            s->auth = FM_AUTH_PASSWORD;
        }
        else if (strcmp(auth, "anon") == 0)
        {
            s->auth = FM_AUTH_ANON;
        }
    }
    if (s->host == NULL)
    {
        s->host = g_strdup("");
    }
    if (s->name == NULL)
    {
        s->name = g_strdup(s->host);
    }
    char *sp = secret_path(id);

    s->has_secret = g_file_test(sp, G_FILE_TEST_IS_REGULAR);
    g_free(sp);
    g_free(proto);
    g_free(auth);
    return s;
}

static GKeyFile *servers_open(void)
{
    GKeyFile *kf = g_key_file_new();
    char *p = servers_path();

    g_key_file_load_from_file(kf, p, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_free(p);
    return kf;
}

GPtrArray *fm_servers_load(void)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(fm_server_free);
    GKeyFile *kf = servers_open();
    gsize n = 0;
    char **groups = g_key_file_get_groups(kf, &n);

    for (gsize i = 0; i < n; i++)
    {
        if (g_key_file_has_key(kf, groups[i], "host", NULL))
        {
            g_ptr_array_add(a, server_from_group(kf, groups[i]));
        }
    }
    g_strfreev(groups);
    g_key_file_free(kf);
    return a;
}

FmServer *fm_server_get(const char *id)
{
    GKeyFile *kf = servers_open();
    FmServer *s = NULL;

    if (id != NULL && g_key_file_has_group(kf, id))
    {
        s = server_from_group(kf, id);
    }
    g_key_file_free(kf);
    return s;
}

/* ---------------------------------------------------------------- gpg */
static char *run_capture(const char *const *argv, const char *input, int *status, char **err_out)
{
    GSubprocessLauncher *l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                                       G_SUBPROCESS_FLAGS_STDERR_PIPE |
                                                       (input != NULL ? G_SUBPROCESS_FLAGS_STDIN_PIPE : 0));
    GError *e = NULL;
    GSubprocess *p = g_subprocess_launcher_spawnv(l, argv, &e);
    char *out = NULL;
    char *errt = NULL;

    g_object_unref(l);
    if (status != NULL)
    {
        *status = -1;
    }
    if (p == NULL)
    {
        if (err_out != NULL)
        {
            *err_out = g_strdup(e->message);
        }
        g_clear_error(&e);
        return NULL;
    }
    if (g_subprocess_communicate_utf8(p, input, NULL, &out, &errt, &e))
    {
        if (status != NULL)
        {
            *status = g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : -1;
        }
    }
    else
    {
        g_clear_error(&e);
    }
    if (err_out != NULL)
    {
        *err_out = errt;
    }
    else
    {
        g_free(errt);
    }
    g_object_unref(p);
    return out;
}

gboolean fm_gpg_available(void)
{
    char *p = g_find_program_in_path("gpg");
    gboolean ok = p != NULL;

    g_free(p);
    return ok;
}

void fm_gpg_key_free(gpointer p)
{
    FmGpgKey *k = p;

    if (k != NULL)
    {
        g_free(k->fpr);
        g_free(k->uid);
        g_free(k->auth_grip);
        g_free(k);
    }
}

char *fm_gpg_key_label(const FmGpgKey *k)
{
    size_t n = strlen(k->fpr);

    return g_strdup_printf("%s  (%s)", k->uid != NULL ? k->uid : "(no name)", n > 8 ? k->fpr + n - 8 : k->fpr);
}

/* gpg --list-secret-keys --with-colons: sec/ssb lines start a key, the fpr and
 * grp lines that follow belong to it. Field 2 is validity, field 12 the
 * capabilities of that one key. */
GPtrArray *fm_gpg_keys(void)
{
    GPtrArray *keys = g_ptr_array_new_with_free_func(fm_gpg_key_free);

    if (!fm_gpg_available())
    {
        return keys;
    }
    const char *argv[] = { "gpg", "--batch", "--no-tty", "--list-secret-keys", "--with-colons",
                           "--with-keygrip", "--fixed-list-mode", NULL };
    char *out = run_capture(argv, NULL, NULL, NULL);

    if (out == NULL)
    {
        return keys;
    }
    FmGpgKey *cur = NULL; /* NULL while skipping an expired or revoked key */
    char type[8] = "";
    gboolean sub_auth = FALSE;
    char **lines = g_strsplit(out, "\n", -1);

    for (int i = 0; lines[i] != NULL; i++)
    {
        char **f = g_strsplit(lines[i], ":", -1);
        guint nf = g_strv_length(f);

        if (nf < 2)
        {
            g_strfreev(f);
            continue;
        }
        if (strcmp(f[0], "sec") == 0 || strcmp(f[0], "ssb") == 0)
        {
            gboolean valid = f[1][0] != 'e' && f[1][0] != 'r' && f[1][0] != 'd' && f[1][0] != 'i';
            const char *caps = nf > 11 ? f[11] : "";

            g_strlcpy(type, f[0], sizeof type);
            if (strcmp(f[0], "sec") == 0)
            {
                cur = NULL;
                if (valid)
                {
                    cur = g_new0(FmGpgKey, 1);
                    g_ptr_array_add(keys, cur);
                    cur->can_enc = strchr(caps, 'e') != NULL;
                }
                sub_auth = valid && strchr(caps, 'a') != NULL;
            }
            else
            {
                sub_auth = valid && strchr(caps, 'a') != NULL;
                if (cur != NULL && valid && strchr(caps, 'e') != NULL)
                {
                    cur->can_enc = TRUE;
                }
            }
        }
        else if (cur != NULL && strcmp(f[0], "fpr") == 0 && nf > 9)
        {
            if (strcmp(type, "sec") == 0 && cur->fpr == NULL)
            {
                cur->fpr = g_strdup(f[9]);
            }
        }
        else if (cur != NULL && strcmp(f[0], "grp") == 0 && nf > 9)
        {
            if (sub_auth && cur->auth_grip == NULL)
            {
                cur->auth_grip = g_strdup(f[9]);
                cur->can_auth = TRUE;
            }
        }
        else if (cur != NULL && strcmp(f[0], "uid") == 0 && nf > 9 && cur->uid == NULL)
        {
            cur->uid = g_strdup(f[9]);
        }
        g_strfreev(f);
    }
    g_strfreev(lines);
    g_free(out);
    for (guint i = keys->len; i > 0; i--)
    {
        FmGpgKey *k = g_ptr_array_index(keys, i - 1);

        if (k->fpr == NULL)
        {
            g_ptr_array_remove_index(keys, i - 1);
        }
    }
    return keys;
}

static gboolean gpg_encrypt_to(const char *fpr, const char *secret, const char *outfile, char **err)
{
    const char *argv[] = { "gpg", "--batch", "--yes", "--quiet", "--no-tty", "--trust-model", "always",
                           "--armor", "--encrypt", "-r", fpr, "-o", outfile, NULL };
    int status = -1;
    char *e = NULL;
    char *out = run_capture(argv, secret, &status, &e);

    g_free(out);
    if (status == 0)
    {
        g_chmod(outfile, 0600);
    }
    if (status != 0)
    {
        if (err != NULL)
        {
            *err = g_strdup_printf("gpg could not encrypt: %s", e != NULL && e[0] != '\0' ? g_strstrip(e) : "unknown error");
        }
        g_free(e);
        return FALSE;
    }
    g_free(e);
    return TRUE;
}

/* decrypt in the background: pinentry (through gpg-agent) may ask for the key's passphrase */
typedef void (*SecretCb)(char *secret, const char *error, gpointer data);

typedef struct
{
    SecretCb cb;
    gpointer data;
} DecReq;

static void decrypt_done(GObject *src, GAsyncResult *res, gpointer data)
{
    DecReq *rq = data;
    char *out = NULL;
    char *err = NULL;
    GError *e = NULL;

    if (g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, &err, &e) &&
        g_subprocess_get_if_exited(G_SUBPROCESS(src)) && g_subprocess_get_exit_status(G_SUBPROCESS(src)) == 0)
    {
        rq->cb(out, NULL, rq->data); /* takes ownership of out */
    }
    else
    {
        char *msg = g_strdup(err != NULL && err[0] != '\0' ? g_strstrip(err) : (e != NULL ? e->message : "gpg failed"));

        wipe_free(out);
        rq->cb(NULL, msg, rq->data);
        g_free(msg);
    }
    g_free(err);
    g_clear_error(&e);
    g_object_unref(src);
    g_free(rq);
}

static void gpg_decrypt_async(const char *file, SecretCb cb, gpointer data)
{
    const char *argv[] = { "gpg", "--batch", "--quiet", "--decrypt", file, NULL };
    GError *e = NULL;
    GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e);

    if (p == NULL)
    {
        cb(NULL, e->message, data);
        g_clear_error(&e);
        return;
    }
    DecReq *rq = g_new0(DecReq, 1);

    rq->cb = cb;
    rq->data = data;
    g_subprocess_communicate_utf8_async(p, NULL, NULL, decrypt_done, rq);
}

/* ---------------------------------------------------------------- gpg-agent as ssh-agent */
static char *gpgconf_dir(const char *name)
{
    const char *argv[] = { "gpgconf", "--list-dirs", name, NULL };
    int st = -1;
    char *out = run_capture(argv, NULL, &st, NULL);

    if (out == NULL || st != 0)
    {
        g_free(out);
        return NULL;
    }
    g_strstrip(out);
    if (out[0] == '\0')
    {
        g_free(out);
        return NULL;
    }
    return out;
}

static gboolean agent_socket_ready(const char *sock)
{
    return sock != NULL && g_file_test(sock, G_FILE_TEST_EXISTS);
}

/* make sure the authentication subkey (by keygrip) may be used through ssh */
static void sshcontrol_allow(const char *grip)
{
    char *home = gpgconf_dir("homedir");

    if (home == NULL || grip == NULL)
    {
        g_free(home);
        return;
    }
    char *path = g_build_filename(home, "sshcontrol", NULL);
    char *text = NULL;
    gboolean have = FALSE;

    if (g_file_get_contents(path, &text, NULL, NULL))
    {
        char **lines = g_strsplit(text, "\n", -1);

        for (int i = 0; lines[i] != NULL; i++)
        {
            const char *l = lines[i];

            while (*l == ' ' || *l == '!')
            {
                l++;
            }
            if (l[0] != '#' && g_ascii_strncasecmp(l, grip, strlen(grip)) == 0)
            {
                have = TRUE;
            }
        }
        g_strfreev(lines);
    }
    if (!have)
    {
        GString *out = g_string_new(text != NULL ? text : "");

        if (out->len > 0 && out->str[out->len - 1] != '\n')
        {
            g_string_append_c(out, '\n');
        }
        g_string_append_printf(out, "%s\n", grip);
        g_file_set_contents(path, out->str, (gssize)out->len, NULL);
        g_chmod(path, 0600);
        g_string_free(out, TRUE);
    }
    g_free(text);
    g_free(path);
    g_free(home);
}

/* NULL when the socket is usable, else a plain sentence telling what to do */
char *fm_gpg_ssh_hint(void)
{
    char *sock = gpgconf_dir("agent-ssh-socket");
    char *hint = NULL;

    if (sock == NULL)
    {
        return g_strdup("gpgconf was not found. Install gnupg.");
    }
    if (!agent_socket_ready(sock))
    {
        const char *l1[] = { "gpgconf", "--launch", "gpg-agent", NULL };
        const char *l2[] = { "systemctl", "--user", "start", "gpg-agent-ssh.socket", NULL };
        int st;

        g_free(run_capture(l1, NULL, &st, NULL));
        if (!agent_socket_ready(sock))
        {
            g_free(run_capture(l2, NULL, &st, NULL));
        }
        if (!agent_socket_ready(sock))
        {
            hint = g_strdup("gpg-agent is not serving ssh. Run: systemctl --user enable --now gpg-agent-ssh.socket "
                            "(or add enable-ssh-support to ~/.gnupg/gpg-agent.conf and restart the agent).");
        }
    }
    g_free(sock);
    return hint;
}

/* ---------------------------------------------------------------- ssh config */
static const char *home_dir(void)
{
    return g_get_home_dir();
}

static char *tilde_path(const char *p)
{
    const char *h = home_dir();
    size_t n = strlen(h);

    if (strncmp(p, h, n) == 0 && (p[n] == '/' || p[n] == '\0'))
    {
        return g_strdup_printf("~%s", p + n);
    }
    return g_strdup(p);
}

static char *ssh_quote(const char *p)
{
    /* a path with spaces has to be quoted, and then ssh does not expand ~ */
    if (strchr(p, ' ') != NULL)
    {
        return g_strdup_printf("\"%s\"", p);
    }
    return tilde_path(p);
}

/* one Include line in ~/.ssh/config, before any Host block so it applies globally */
static void ensure_ssh_include(void)
{
    char *dir = g_build_filename(home_dir(), ".ssh", NULL);
    char *cfg = g_build_filename(dir, "config", NULL);
    char *mine = ssh_config_path();
    char *quoted = ssh_quote(mine);
    char *line = g_strdup_printf("Include %s", quoted);
    char *text = NULL;
    char *target = realpath(cfg, NULL); /* keep a symlinked config (dotfile managers) a symlink */

    g_mkdir_with_parents(dir, 0700);
    if (target == NULL)
    {
        target = g_strdup(cfg);
    }
    if (g_file_get_contents(target, &text, NULL, NULL) && strstr(text, line) != NULL)
    {
        goto out;
    }
    {
        char *tpl = g_strdup_printf("# macglass Files: saved servers\n%s\n\n%s", line, text != NULL ? text : "");

        g_file_set_contents(target, tpl, -1, NULL);
        g_chmod(target, 0600);
        g_free(tpl);
    }
out:
    free(target);
    g_free(text);
    g_free(line);
    g_free(quoted);
    g_free(mine);
    g_free(cfg);
    g_free(dir);
}

static void write_ssh_config(GPtrArray *servers)
{
    GString *out = g_string_new("# Written by macglass Files. Edit the servers in the app, not here.\n\n");
    char *agent_sock = NULL;

    for (guint i = 0; i < servers->len; i++)
    {
        FmServer *s = g_ptr_array_index(servers, i);

        if (s->proto != FM_PROTO_SFTP)
        {
            continue;
        }
        g_string_append_printf(out, "Host macglass-%s\n    HostName %s\n", s->id, s->host);
        if (s->port > 0)
        {
            g_string_append_printf(out, "    Port %d\n", s->port);
        }
        if (s->user != NULL)
        {
            g_string_append_printf(out, "    User %s\n", s->user);
        }
        switch (s->auth)
        {
        case FM_AUTH_KEYFILE:
            if (s->keyfile != NULL)
            {
                char *q = ssh_quote(s->keyfile);

                g_string_append_printf(out, "    IdentityFile %s\n    IdentitiesOnly yes\n", q);
                g_free(q);
            }
            g_string_append(out, "    PreferredAuthentications publickey\n");
            break;
        case FM_AUTH_GPGAGENT:
            if (agent_sock == NULL)
            {
                agent_sock = gpgconf_dir("agent-ssh-socket");
            }
            if (agent_sock != NULL)
            {
                g_string_append_printf(out, "    IdentityAgent \"%s\"\n", agent_sock);
            }
            g_string_append(out, "    PreferredAuthentications publickey\n");
            break;
        case FM_AUTH_PASSWORD:
            g_string_append(out, "    PubkeyAuthentication no\n    PreferredAuthentications password,keyboard-interactive\n");
            break;
        default:
            break;
        }
        g_string_append(out, "\n");
    }
    char *path = ssh_config_path();
    char *dir = g_path_get_dirname(path);

    g_mkdir_with_parents(dir, 0700);
    g_file_set_contents(path, out->str, (gssize)out->len, NULL);
    g_chmod(path, 0600);
    g_free(dir);
    g_free(path);
    g_free(agent_sock);
    g_string_free(out, TRUE);
}

/* ---------------------------------------------------------------- storing */
static const char *auth_name(FmAuth a)
{
    switch (a)
    {
    case FM_AUTH_KEYFILE:
        return "key";
    case FM_AUTH_GPGAGENT:
        return "gpg";
    case FM_AUTH_PASSWORD:
        return "password";
    case FM_AUTH_ANON:
        return "anon";
    default:
        return "default";
    }
}

static void set_or_drop(GKeyFile *kf, const char *g, const char *k, const char *v)
{
    if (v != NULL && v[0] != '\0')
    {
        g_key_file_set_string(kf, g, k, v);
    }
    else
    {
        g_key_file_remove_key(kf, g, k, NULL);
    }
}

static void save_all(GKeyFile *kf)
{
    char *path = servers_path();
    char *dir = g_path_get_dirname(path);
    gsize len = 0;
    char *data = g_key_file_to_data(kf, &len, NULL);

    g_mkdir_with_parents(dir, 0700);
    g_file_set_contents(path, data, (gssize)len, NULL);
    g_chmod(path, 0600);
    g_free(data);
    g_free(dir);
    g_free(path);

    GPtrArray *all = fm_servers_load();

    write_ssh_config(all);
    for (guint i = 0; i < all->len; i++)
    {
        if (((FmServer *)g_ptr_array_index(all, i))->proto == FM_PROTO_SFTP)
        {
            ensure_ssh_include();
            break;
        }
    }
    g_ptr_array_free(all, TRUE);
    fm_sidebar_rebuild_all();
}

gboolean fm_server_store(FmServer *s, const char *secret, gboolean clear_secret, char **err)
{
    char *sp = secret_path(s->id);
    gboolean ok = TRUE;

    if (secret != NULL && secret[0] != '\0')
    {
        char *dir = g_path_get_dirname(sp);

        if (s->gpg_pass == NULL)
        {
            *err = g_strdup("Choose a GPG key to encrypt the saved password with.");
            ok = FALSE;
        }
        else
        {
            g_mkdir_with_parents(dir, 0700);
            ok = gpg_encrypt_to(s->gpg_pass, secret, sp, err);
        }
        g_free(dir);
    }
    else if (clear_secret)
    {
        g_unlink(sp);
    }
    g_free(sp);
    if (!ok)
    {
        return FALSE;
    }
    GKeyFile *kf = servers_open();

    g_key_file_set_string(kf, s->id, "name", s->name);
    g_key_file_set_string(kf, s->id, "proto", s->proto == FM_PROTO_FTP ? "ftp" : "sftp");
    g_key_file_set_string(kf, s->id, "host", s->host);
    g_key_file_set_integer(kf, s->id, "port", s->port);
    g_key_file_set_string(kf, s->id, "auth", auth_name(s->auth));
    set_or_drop(kf, s->id, "user", s->user);
    set_or_drop(kf, s->id, "path", s->path);
    set_or_drop(kf, s->id, "keyfile", s->keyfile);
    set_or_drop(kf, s->id, "gpg_auth", s->gpg_auth);
    set_or_drop(kf, s->id, "gpg_pass", s->gpg_pass);
    save_all(kf);
    g_key_file_free(kf);
    return TRUE;
}

void fm_server_delete(const char *id)
{
    GKeyFile *kf = servers_open();
    char *sp = secret_path(id);

    g_unlink(sp);
    g_free(sp);
    g_key_file_remove_group(kf, id, NULL);
    save_all(kf);
    g_key_file_free(kf);
}

/* ---------------------------------------------------------------- uris and mounts */
char *fm_server_uri(const FmServer *s)
{
    if (s->proto == FM_PROTO_SFTP)
    {
        return g_strdup_printf("sftp://macglass-%s/", s->id);
    }
    char *user = (s->user != NULL && s->auth != FM_AUTH_ANON) ? g_uri_escape_string(s->user, NULL, FALSE) : NULL;
    GString *u = g_string_new("ftp://");

    if (user != NULL)
    {
        g_string_append_printf(u, "%s@", user);
    }
    g_string_append(u, s->host);
    if (s->port > 0 && s->port != 21)
    {
        g_string_append_printf(u, ":%d", s->port);
    }
    g_string_append_c(u, '/');
    g_free(user);
    return g_string_free(u, FALSE);
}

static gboolean root_matches(const FmServer *s, GFile *root)
{
    char *uri = g_file_get_uri(root);
    GUri *g = g_uri_parse(uri, G_URI_FLAGS_PARSE_RELAXED | G_URI_FLAGS_ENCODED, NULL);
    gboolean hit = FALSE;

    if (g != NULL)
    {
        const char *scheme = g_uri_get_scheme(g);
        const char *host = g_uri_get_host(g);

        if (s->proto == FM_PROTO_SFTP && strcmp(scheme, "sftp") == 0 && host != NULL)
        {
            char *want = g_strdup_printf("macglass-%s", s->id);

            hit = g_ascii_strcasecmp(host, want) == 0;
            g_free(want);
        }
        else if (s->proto == FM_PROTO_FTP && strcmp(scheme, "ftp") == 0 && host != NULL)
        {
            int port = g_uri_get_port(g);
            char *user = g_uri_get_user(g) != NULL ? g_uri_unescape_string(g_uri_get_user(g), NULL) : NULL;

            const char *want = s->auth == FM_AUTH_ANON ? "" : s->user; /* NULL: any account */
            const char *have = (user == NULL || strcmp(user, "anonymous") == 0) ? "" : user;

            hit = g_ascii_strcasecmp(host, s->host) == 0 && (port <= 0 ? 21 : port) == (s->port > 0 ? s->port : 21) &&
                  (want == NULL || strcmp(want, have) == 0);
            g_free(user);
        }
        g_uri_unref(g);
    }
    g_free(uri);
    return hit;
}

static gboolean mount_matches(const FmServer *s, GMount *m)
{
    GFile *root = g_mount_get_root(m);
    gboolean hit = root_matches(s, root);

    g_object_unref(root);
    return hit;
}

GMount *fm_server_mount(const FmServer *s)
{
    GVolumeMonitor *vm = g_volume_monitor_get();
    GList *mounts = g_volume_monitor_get_mounts(vm);
    GMount *found = NULL;

    for (GList *l = mounts; l != NULL && found == NULL; l = l->next)
    {
        if (!g_mount_is_shadowed(l->data) && mount_matches(s, l->data))
        {
            found = g_object_ref(l->data);
        }
    }
    g_list_free_full(mounts, g_object_unref);
    g_object_unref(vm);
    return found;
}

gboolean fm_server_owns_mount(GMount *m)
{
    GPtrArray *all = fm_servers_load();
    gboolean hit = FALSE;

    for (guint i = 0; i < all->len && !hit; i++)
    {
        hit = mount_matches(g_ptr_array_index(all, i), m);
    }
    g_ptr_array_free(all, TRUE);
    return hit;
}

char *fm_server_public_key(const FmServer *s)
{
    if (s->auth == FM_AUTH_KEYFILE && s->keyfile != NULL)
    {
        char *pub = g_strdup_printf("%s.pub", s->keyfile);
        char *text = NULL;

        if (g_file_get_contents(pub, &text, NULL, NULL))
        {
            g_free(pub);
            return g_strstrip(text);
        }
        g_free(pub);
        /* derive it with ssh-keygen (works when the key has no passphrase) */
        const char *argv[] = { "ssh-keygen", "-y", "-P", "", "-f", s->keyfile, NULL };
        int st = -1;
        char *out = run_capture(argv, NULL, &st, NULL);

        if (st == 0 && out != NULL)
        {
            return g_strstrip(out);
        }
        g_free(out);
    }
    else if (s->auth == FM_AUTH_GPGAGENT && s->gpg_auth != NULL)
    {
        const char *argv[] = { "gpg", "--batch", "--no-tty", "--export-ssh-key", s->gpg_auth, NULL };
        int st = -1;
        char *out = run_capture(argv, NULL, &st, NULL);

        if (st == 0 && out != NULL && out[0] != '\0')
        {
            return g_strstrip(out);
        }
        g_free(out);
    }
    return NULL;
}

/* the display name of a server for the root of its mount (path bar), or NULL */
char *fm_server_name_for_root(GFile *root)
{
    GPtrArray *all = fm_servers_load();
    char *name = NULL;

    if (g_file_has_uri_scheme(root, "sftp") || g_file_has_uri_scheme(root, "ftp"))
    {
        for (guint i = 0; i < all->len && name == NULL; i++)
        {
            FmServer *s = g_ptr_array_index(all, i);

            if (root_matches(s, root))
            {
                name = g_strdup(s->name);
            }
        }
    }
    g_ptr_array_free(all, TRUE);
    return name;
}

/* ---------------------------------------------------------------- connecting */
typedef struct
{
    FmWindow *w;
    FmServer *srv;
    GFile *loc;
    GMountOperation *op;
    gboolean new_tab;
    gboolean tried_secret;
    int asks; /* password prompts so far: more than one means the last answer was refused */
    gboolean remember_pending; /* user ticked "remember" in the password sheet */
} Conn;

static GHashTable *connecting; /* id -> Conn, no second connect while one runs */

static FmWindow *live_window(FmWindow *w)
{
    GList *ws = fm_windows();

    if (g_list_find(ws, w) != NULL)
    {
        return w;
    }
    return ws != NULL ? ws->data : NULL;
}

static void conn_free(Conn *c)
{
    g_hash_table_remove(connecting, c->srv->id);
    g_clear_object(&c->loc);
    g_clear_object(&c->op);
    fm_server_free(c->srv);
    g_free(c);
}

static void conn_toast(Conn *c, const char *fmt, const char *detail)
{
    FmWindow *w = live_window(c->w);

    if (w != NULL)
    {
        char *msg = g_strdup_printf(fmt, detail);

        fm_toast(w, msg);
        g_free(msg);
    }
}

static void on_password_sheet(int button, const char *text, gboolean checked, gpointer data)
{
    Conn *c = data;

    if (button != 1)
    {
        g_mount_operation_reply(c->op, G_MOUNT_OPERATION_ABORTED);
        return;
    }
    g_mount_operation_set_password(c->op, text);
    if (checked && c->srv->gpg_pass != NULL && text[0] != '\0')
    {
        char *err = NULL;
        char *sp = secret_path(c->srv->id);
        char *dir = g_path_get_dirname(sp);

        g_mkdir_with_parents(dir, 0700);
        if (gpg_encrypt_to(c->srv->gpg_pass, text, sp, &err))
        {
            conn_toast(c, "Password saved (%s)", "encrypted with your GPG key");
        }
        g_free(err);
        g_free(dir);
        g_free(sp);
    }
    g_mount_operation_reply(c->op, G_MOUNT_OPERATION_HANDLED);
}

static void ask_with_sheet(Conn *c, const char *message)
{
    FmWindow *w = live_window(c->w);
    static const char *const btns[] = { "Cancel", "Connect", NULL };

    if (w == NULL)
    {
        g_mount_operation_reply(c->op, G_MOUNT_OPERATION_ABORTED);
        return;
    }
    char *title = g_strdup_printf("Sign in to %s", c->srv->name);
    gboolean can_save = c->srv->gpg_pass != NULL && fm_gpg_available();

    fm_sheet_password(w, title, message, can_save ? "Remember (encrypted with your GPG key)" : NULL, btns, -1,
                      on_password_sheet, c);
    g_free(title);
}

static void on_secret_ready(char *secret, const char *error, gpointer data)
{
    Conn *c = data;

    if (secret != NULL)
    {
        g_mount_operation_set_password(c->op, secret);
        wipe_free(secret);
        g_mount_operation_reply(c->op, G_MOUNT_OPERATION_HANDLED);
        return;
    }
    char *msg = g_strdup_printf("The saved password could not be unlocked (%s). Type it instead.",
                                error != NULL ? error : "unknown error");

    ask_with_sheet(c, msg);
    g_free(msg);
}

static void on_ask_password(GMountOperation *op, const char *message, const char *default_user,
                            const char *default_domain, GAskPasswordFlags flags, gpointer data)
{
    Conn *c = data;

    /* a plain GMountOperation would abort in its default handler; we answer later */
    g_signal_stop_emission_by_name(op, "ask-password");
    if ((flags & G_ASK_PASSWORD_ANONYMOUS_SUPPORTED) != 0 && c->srv->auth == FM_AUTH_ANON)
    {
        g_mount_operation_set_anonymous(op, TRUE);
        g_mount_operation_reply(op, G_MOUNT_OPERATION_HANDLED);
        return;
    }
    if ((flags & G_ASK_PASSWORD_NEED_USERNAME) != 0)
    {
        const char *u = c->srv->user != NULL ? c->srv->user : (default_user != NULL ? default_user : g_get_user_name());

        g_mount_operation_set_username(op, u);
    }
    if ((flags & G_ASK_PASSWORD_NEED_PASSWORD) == 0)
    {
        g_mount_operation_reply(op, G_MOUNT_OPERATION_HANDLED);
        return;
    }
    if (!c->tried_secret && c->srv->has_secret)
    {
        c->tried_secret = TRUE;
        char *sp = secret_path(c->srv->id);

        gpg_decrypt_async(sp, on_secret_ready, c);
        g_free(sp);
        return;
    }
    c->asks++;
    if (c->asks > 1)
    {
        char *m = g_strdup_printf("That password was not accepted. Try again.\n%s", message);

        ask_with_sheet(c, m);
        g_free(m);
        return;
    }
    ask_with_sheet(c, message);
}

static void on_question_sheet(int button, const char *text, gboolean checked, gpointer data)
{
    Conn *c = data;
    char **order = g_object_get_data(G_OBJECT(c->op), "fm-order");
    guint n = g_strv_length(order);

    if (button < 0 || (guint)button >= n)
    {
        g_mount_operation_reply(c->op, G_MOUNT_OPERATION_ABORTED);
        return;
    }
    g_mount_operation_set_choice(c->op, atoi(order[button]));
    g_mount_operation_reply(c->op, G_MOUNT_OPERATION_HANDLED);
}

/* host key questions: the safe answer (anything that says cancel) goes last, which makes it the default */
static void on_ask_question(GMountOperation *op, const char *message, const char **choices, gpointer data)
{
    Conn *c = data;
    FmWindow *w = live_window(c->w);
    GPtrArray *labels = g_ptr_array_new();

    g_signal_stop_emission_by_name(op, "ask-question");
    GPtrArray *map = g_ptr_array_new();
    guint n = g_strv_length((char **)choices);

    if (w == NULL)
    {
        g_mount_operation_reply(op, G_MOUNT_OPERATION_ABORTED);
        g_ptr_array_free(labels, TRUE);
        g_ptr_array_free(map, TRUE);
        return;
    }
    for (int pass = 0; pass < 2; pass++)
    {
        for (guint i = 0; i < n; i++)
        {
            gboolean cancel = strstr(choices[i], "ancel") != NULL || strstr(choices[i], "No") == choices[i];

            if ((pass == 0) != cancel)
            {
                g_ptr_array_add(labels, (gpointer)choices[i]);
                g_ptr_array_add(map, g_strdup_printf("%u", i));
            }
        }
    }
    g_ptr_array_add(labels, NULL);
    g_ptr_array_add(map, NULL);
    g_object_set_data_full(G_OBJECT(op), "fm-order", g_strdupv((char **)map->pdata), (GDestroyNotify)g_strfreev);
    char *title = g_strdup_printf("Connect to %s?", c->srv->name);

    fm_sheet(w, title, message, NULL, FALSE, NULL, (const char *const *)labels->pdata, -1, on_question_sheet, c);
    g_free(title);
    g_ptr_array_free(labels, TRUE);
    g_ptr_array_free(map, TRUE);
}

static void open_location(Conn *c, GMount *m)
{
    FmWindow *w = live_window(c->w);
    GFile *dest = NULL;

    if (w == NULL)
    {
        return;
    }
    if (c->srv->path != NULL && strcmp(c->srv->path, "/") != 0)
    {
        GFile *root = g_mount_get_root(m);
        const char *rel = c->srv->path;

        while (*rel == '/')
        {
            rel++;
        }
        dest = g_file_resolve_relative_path(root, rel);
        g_object_unref(root);
    }
    else
    {
        dest = g_mount_get_default_location(m);
    }
    fm_window_open_dir(w, dest, c->new_tab);
    g_object_unref(dest);
}

static void mount_finished(GObject *src, GAsyncResult *res, gpointer data)
{
    Conn *c = data;
    GError *err = NULL;
    gboolean ok = g_file_mount_enclosing_volume_finish(G_FILE(src), res, &err);

    if (!ok && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED))
    {
        ok = TRUE;
        g_clear_error(&err);
    }
    if (ok)
    {
        GMount *m = g_file_find_enclosing_mount(c->loc, NULL, NULL);

        if (m != NULL)
        {
            open_location(c, m);
            g_object_unref(m);
        }
    }
    else if (err != NULL && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED))
    {
        conn_toast(c, "Could not connect: %s", err->message);
    }
    g_clear_error(&err);
    conn_free(c);
}

void fm_server_connect(FmWindow *w, const char *id, gboolean new_tab)
{
    FmServer *s = fm_server_get(id);

    if (connecting == NULL)
    {
        connecting = g_hash_table_new(g_str_hash, g_str_equal);
    }
    if (s == NULL)
    {
        fm_toast(w, "That server no longer exists");
        return;
    }
    if (g_hash_table_contains(connecting, id))
    {
        fm_toast(w, "Still connecting...");
        fm_server_free(s);
        return;
    }
    Conn *c = g_new0(Conn, 1);

    c->w = w;
    c->srv = s;
    c->new_tab = new_tab;
    GMount *have = fm_server_mount(s);

    if (have != NULL)
    {
        open_location(c, have);
        g_object_unref(have);
        fm_server_free(c->srv);
        g_free(c);
        return;
    }
    if (s->proto == FM_PROTO_SFTP)
    {
        GPtrArray *all = fm_servers_load();

        write_ssh_config(all);
        g_ptr_array_free(all, TRUE);
        ensure_ssh_include();
        if (s->auth == FM_AUTH_GPGAGENT)
        {
            GPtrArray *keys = fm_gpg_keys();

            for (guint i = 0; i < keys->len; i++)
            {
                FmGpgKey *k = g_ptr_array_index(keys, i);

                if (s->gpg_auth != NULL && strcmp(k->fpr, s->gpg_auth) == 0)
                {
                    sshcontrol_allow(k->auth_grip);
                }
            }
            g_ptr_array_free(keys, TRUE);
            char *hint = fm_gpg_ssh_hint();

            if (hint != NULL)
            {
                fm_toast(w, hint);
                g_free(hint);
                fm_server_free(c->srv);
                g_free(c);
                return;
            }
        }
    }
    char *uri = fm_server_uri(s);

    c->loc = g_file_new_for_uri(uri);
    g_free(uri);
    c->op = g_mount_operation_new();
    g_signal_connect(c->op, "ask-password", G_CALLBACK(on_ask_password), c);
    g_signal_connect(c->op, "ask-question", G_CALLBACK(on_ask_question), c);
    g_hash_table_insert(connecting, c->srv->id, c);
    char *msg = g_strdup_printf("Connecting to %s...", s->name);

    fm_toast(w, msg);
    g_free(msg);
    g_file_mount_enclosing_volume(c->loc, G_MOUNT_MOUNT_NONE, c->op, NULL, mount_finished, c);
}

static void unmounted(GObject *src, GAsyncResult *res, gpointer data)
{
    GError *err = NULL;
    FmWindow *w = live_window(data);

    if (!g_mount_unmount_with_operation_finish(G_MOUNT(src), res, &err) && w != NULL && err != NULL &&
        !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED))
    {
        char *msg = g_strdup_printf("Could not disconnect: %s", err->message);

        fm_toast(w, msg);
        g_free(msg);
    }
    else if (w != NULL && err == NULL)
    {
        fm_toast(w, "Disconnected");
    }
    g_clear_error(&err);
}

void fm_server_disconnect(FmWindow *w, const char *id)
{
    FmServer *s = fm_server_get(id);

    if (s == NULL)
    {
        return;
    }
    GMount *m = fm_server_mount(s);

    if (m != NULL)
    {
        GMountOperation *op = gtk_mount_operation_new(fm_window_gtk(w));

        g_mount_unmount_with_operation(m, G_MOUNT_UNMOUNT_NONE, op, NULL, unmounted, w);
        g_object_unref(op);
        g_object_unref(m);
    }
    fm_server_free(s);
}
