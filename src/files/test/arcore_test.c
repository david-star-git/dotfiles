/* arcore_test.c : tests for archive sessions. Builds archives with independent
 * tools (zip, tar, 7z, python), edits through the session, and checks the
 * result with independent tools again. Crash tests kill a child process at
 * every step of a save and at random times, then check that the archive is
 * either the old or the new one, fully valid, and that recovery loses nothing.
 *
 *   build/arcore_test            quick run
 *   ARC_STRESS_N=40 build/arcore_test   more random kills
 */
#define _GNU_SOURCE
#include "../arcore.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <locale.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int tests;
static int fails;

#define CHECK(c, ...)                                                       \
    do                                                                      \
    {                                                                       \
        tests++;                                                            \
        if (!(c))                                                           \
        {                                                                   \
            fails++;                                                        \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);            \
            fprintf(stderr, __VA_ARGS__);                                   \
            fputc('\n', stderr);                                            \
        }                                                                   \
    } while (0)

static char *T; /* temp root */
static int n_seq;

static int sh(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static int sh(const char *fmt, ...)
{
    va_list ap;
    char *cmd;
    int st;

    va_start(ap, fmt);
    cmd = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    st = system(cmd);
    g_free(cmd);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 255;
}

static char *file_sha(const char *path)
{
    gchar *data = NULL;
    gsize len = 0;
    char *sum;

    if (!g_file_get_contents(path, &data, &len, NULL))
    {
        return NULL;
    }
    sum = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)data, len);
    g_free(data);
    return sum;
}

static char *newdir(const char *tag)
{
    char *d = g_strdup_printf("%s/%s-%d", T, tag, ++n_seq);

    g_mkdir_with_parents(d, 0755);
    return d;
}

/* ---- fixtures */
static void make_model(const char *dir, gboolean big)
{
    sh("mkdir -p '%s/sub/deep' '%s/empty' '%s/META-INF'", dir, dir, dir);
    sh("printf 'hello\\n' > '%s/hello.txt'", dir);
    sh("printf 'alpha\\n' > '%s/sub/a.txt'", dir);
    sh("head -c 300000 /dev/urandom > '%s/sub/deep/b.bin'", dir);
    sh("printf '#!/bin/sh\\necho hi\\n' > '%s/script.sh'; chmod 755 '%s/script.sh'", dir, dir);
    sh("printf 'uni\\n' > '%s/\xc3\xbcn\xc3\xaf.txt'", dir);
    sh("printf 'Manifest-Version: 1.0\\n' > '%s/META-INF/MANIFEST.MF'", dir);
    sh("ln -s hello.txt '%s/link'", dir);
    if (big)
    {
        sh("head -c 30000000 /dev/urandom > '%s/big.bin'", dir);
    }
}

static const char *const NAMES = "META-INF hello.txt sub empty link script.sh \xc3\xbcn\xc3\xaf.txt";

typedef struct
{
    const char *name; /* file name */
    const char *how;  /* creator */
} Fix;

static const Fix FIXES[] = {
    { "t.zip", "zip" },       { "t.jar", "zip" },      { "t.tar", "tar" },       { "t.tar.gz", "targz" },
    { "t.tar.bz2", "tarbz" }, { "t.tar.xz", "tarxz" }, { "t.tar.zst", "tarzst" }, { "t.7z", "7z" },
    { "t.daedalus", "pyzip" }, { NULL, NULL }
};

static void make_archive(const char *how, const char *model, const char *out, const char *extra)
{
    int rc = 0;

    if (strcmp(how, "zip") == 0)
    {
        rc = sh("cd '%s' && zip -qry '%s' %s %s", model, out, NAMES, extra);
    }
    else if (strcmp(how, "tar") == 0)
    {
        rc = sh("cd '%s' && tar -cf '%s' %s %s", model, out, NAMES, extra);
    }
    else if (strcmp(how, "targz") == 0)
    {
        rc = sh("cd '%s' && tar -czf '%s' . ", model, out);
    }
    else if (strcmp(how, "tarbz") == 0)
    {
        rc = sh("cd '%s' && tar -cjf '%s' %s %s", model, out, NAMES, extra);
    }
    else if (strcmp(how, "tarxz") == 0)
    {
        rc = sh("cd '%s' && tar -cJf '%s' . ", model, out);
    }
    else if (strcmp(how, "tarzst") == 0)
    {
        rc = sh("cd '%s' && tar --zstd -cf '%s' %s %s", model, out, NAMES, extra);
    }
    else if (strcmp(how, "7z") == 0)
    {
        rc = sh("cd '%s' && 7z a -snl -bso0 -bsp0 -bse0 '%s' %s %s", model, out, NAMES, extra);
    }
    else if (strcmp(how, "pyzip") == 0)
    {
        /* like the Java written .daedalus: data descriptors, no unix modes, no directory entries */
        rc = sh("cd '%s' && python3 -I -c \"import zipfile,sys,os\n"
                "z=zipfile.ZipFile(sys.argv[1],'w',zipfile.ZIP_DEFLATED)\n"
                "for r,d,f in os.walk('.'):\n"
                "  d.sort(); f.sort()\n"
                "  for n in f:\n"
                "    p=os.path.join(r,n)\n"
                "    if not os.path.islink(p): z.write(p, p[2:])\n"
                "z.close()\" '%s'", model, out);
    }
    if (rc != 0)
    {
        fprintf(stderr, "fixture failed: %s\n", how);
        exit(2);
    }
}

/* the edit used everywhere; applied to a tree or to the model directory */
static void apply_edit(const char *root)
{
    sh("cd '%s' && printf 'changed text\\nsecond line\\n' > hello.txt && mkdir -p newdir && printf 'x\\n' > newdir/x.txt "
       "&& rm -f sub/a.txt && mv script.sh run.sh && mkdir -p emptynew && rm -f META-INF/nothing",
       root);
}

static void apply_edit2(const char *root)
{
    sh("cd '%s' && printf 'more\\n' >> newdir/x.txt && rm -rf sub/deep && printf 'k\\n' > k.txt", root);
}

/* independent validity test of an archive file */
static gboolean ext_valid(const char *path)
{
    if (g_str_has_suffix(path, ".7z"))
    {
        return sh("7z t -bso0 -bsp0 '%s' >/dev/null 2>&1", path) == 0;
    }
    if (g_str_has_suffix(path, ".zip") || g_str_has_suffix(path, ".jar") || g_str_has_suffix(path, ".daedalus"))
    {
        return sh("unzip -tqq '%s' >/dev/null 2>&1", path) == 0 &&
               sh("python3 -I -c \"import zipfile,sys; sys.exit(1 if zipfile.ZipFile(sys.argv[1]).testzip() else 0)\" '%s'",
                  path) == 0;
    }
    return sh("tar -tf '%s' >/dev/null 2>&1", path) == 0;
}

/* does the archive extract (with independent tools) to exactly the model? */
static gboolean ext_equals(const char *path, const char *model)
{
    char *d = newdir("ext");
    int rc;
    gboolean ok;

    if (g_str_has_suffix(path, ".7z"))
    {
        rc = sh("7z x -snl -bso0 -bsp0 -y -o'%s' '%s' >/dev/null 2>&1", d, path);
    }
    else
    {
        rc = sh("bsdtar -xf '%s' -C '%s' 2>/dev/null", path, d);
    }
    ok = rc == 0 && sh("diff -r --no-dereference '%s' '%s' >/dev/null 2>&1", model, d) == 0;
    if (!ok)
    {
        sh("diff -r --no-dereference '%s' '%s' 2>&1 | head -5 >&2", model, d);
    }
    g_free(d);
    return ok;
}

static gboolean tree_equals(const char *tree, const char *model)
{
    return sh("diff -r --no-dereference '%s' '%s' >/dev/null 2>&1", model, tree) == 0;
}

static int count_files(const char *dir)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    int n = 0;

    if (d != NULL)
    {
        while (g_dir_read_name(d) != NULL)
        {
            n++;
        }
        g_dir_close(d);
    }
    return n;
}

static int count_temps(const char *dir)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    const char *n;
    int c = 0;

    if (d != NULL)
    {
        while ((n = g_dir_read_name(d)) != NULL)
        {
            if (strstr(n, ".mgtmp-") != NULL)
            {
                c++;
            }
        }
        g_dir_close(d);
    }
    return c;
}

static int backups_for(ArcSession *s)
{
    char *d = g_build_filename(arc_backup_root(), s->id, NULL);
    int n = count_files(d);

    g_free(d);
    return n;
}

static void fresh_roots(void)
{
    char *st = newdir("state");
    char *bk = newdir("backups");

    arc_config(st, bk);
    g_free(st);
    g_free(bk);
}

/* ---- tests */
static void test_basic(const Fix *f)
{
    char *work = newdir("basic");
    char *model = g_strdup_printf("%s/model", work);
    char *model0 = g_strdup_printf("%s/model0", work);
    char *arc = g_strdup_printf("%s/%s", work, f->name);
    char *orig_sha;
    ArcSession *s;
    GError *err = NULL;
    ArcSaved sv = { 0 };
    ArcDiff d;

    fresh_roots();
    make_model(model, FALSE);
    sh("cp -a '%s' '%s'", model, model0);
    make_archive(f->how, model, arc, "");
    orig_sha = file_sha(arc);
    CHECK(ext_valid(arc), "%s: fixture valid", f->name);

    s = arc_open(arc, NULL, NULL, NULL, &err);
    CHECK(s != NULL, "%s: open: %s", f->name, err != NULL ? err->message : "?");
    if (s == NULL)
    {
        g_clear_error(&err);
        return;
    }
    CHECK(s->editable, "%s: editable (%s)", f->name, s->ro_reason != NULL ? s->ro_reason : "");
    CHECK(tree_equals(s->tree, model0) || g_str_has_suffix(f->name, ".daedalus"), "%s: tree equals fixture", f->name);
    if (g_str_has_suffix(f->name, ".daedalus"))
    {
        /* no directory entries in this one: empty dir is gone, link was skipped by the creator */
        sh("rmdir '%s/empty' 2>/dev/null; rm -f '%s/link'", model, model);
        sh("rmdir '%s/empty' 2>/dev/null; rm -f '%s/link'", model0, model0);
        CHECK(tree_equals(s->tree, model0), "%s: tree equals fixture (no dirs)", f->name);
    }
    CHECK(arc_scan(s, &d, NULL) && !d.dirty, "%s: clean after open", f->name);
    g_free(d.example);

    /* saving a clean session changes nothing */
    CHECK(arc_save(s, &sv, &err), "%s: save clean", f->name);
    CHECK(g_strcmp0(orig_sha, file_sha(arc)) == 0, "%s: clean save leaves the file", f->name);
    arc_saved_clear(&sv);

    /* mode: executable bit survives extraction (not for the Java style zip) */
    if (!g_str_has_suffix(f->name, ".daedalus"))
    {
        char *sp = g_build_filename(s->tree, "script.sh", NULL);
        struct stat st;

        CHECK(stat(sp, &st) == 0 && (st.st_mode & 0100), "%s: exec bit kept in tree", f->name);
        g_free(sp);
    }

    /* edit 1 */
    apply_edit(s->tree);
    apply_edit(model);
    CHECK(arc_scan(s, &d, NULL) && d.dirty && d.n_added >= 2 && d.n_removed >= 2 && d.n_modified >= 1,
          "%s: dirty: +%d -%d ~%d", f->name, d.n_added, d.n_removed, d.n_modified);
    g_free(d.example);
    CHECK(arc_save(s, &sv, &err), "%s: save: %s", f->name, err != NULL ? err->message : "?");
    g_clear_error(&err);
    CHECK(!sv.copy && sv.backup != NULL, "%s: backup made", f->name);
    CHECK(sv.backup != NULL && g_strcmp0(file_sha(sv.backup), orig_sha) == 0, "%s: backup is the old archive", f->name);
    CHECK(ext_valid(arc), "%s: valid after save", f->name);
    CHECK(ext_equals(arc, model), "%s: extracts to the edited model", f->name);
    CHECK(count_temps(work) == 0, "%s: no temp files left", f->name);
    CHECK(arc_scan(s, &d, NULL) && !d.dirty, "%s: clean after save (+%d -%d ~%d %s)", f->name, d.n_added, d.n_removed,
          d.n_modified, d.example != NULL ? d.example : "");
    g_free(d.example);
    CHECK(!arc_source_changed(s), "%s: source stat tracked", f->name);
    arc_saved_clear(&sv);

    /* the jar keeps META-INF first */
    if (g_str_has_suffix(f->name, ".jar"))
    {
        char *first = NULL;

        first = g_strdup_printf("unzip -Z1 '%s' | head -1 | grep -q '^META-INF'", arc);
        CHECK(sh("%s", first) == 0, "jar keeps META-INF first");
        g_free(first);
    }

    /* edit 2, second backup */
    apply_edit2(s->tree);
    apply_edit2(model);

    sleep(1); /* backup names are per second */
    CHECK(arc_save(s, &sv, &err), "%s: save 2: %s", f->name, err != NULL ? err->message : "?");
    g_clear_error(&err);
    CHECK(ext_equals(arc, model), "%s: extracts to model 2", f->name);
    CHECK(backups_for(s) == 2, "%s: two backups (%d)", f->name, backups_for(s));
    arc_saved_clear(&sv);

    /* reopen from scratch: same content */
    arc_unref(s);
    s = arc_open(arc, NULL, NULL, NULL, &err);
    CHECK(s != NULL && tree_equals(s->tree, model), "%s: reopen equals model", f->name);
    g_clear_error(&err);
    arc_unref(s);
    g_free(orig_sha);
    g_free(work);
    g_free(model);
    g_free(model0);
    g_free(arc);
}

static void test_everything_deleted(void)
{
    const char *kinds[] = { "t.zip", "zip", "t.tar.gz", "targz", "t.7z", "7z", NULL };

    for (int i = 0; kinds[i] != NULL; i += 2)
    {
        char *work = newdir("del");
        char *model = g_strdup_printf("%s/model", work);
        char *arc = g_strdup_printf("%s/%s", work, kinds[i]);
        ArcSession *s;
        GError *err = NULL;
        ArcSaved sv = { 0 };

        fresh_roots();
        make_model(model, FALSE);
        make_archive(kinds[i + 1], model, arc, "");
        s = arc_open(arc, NULL, NULL, NULL, &err);
        CHECK(s != NULL, "open");
        if (s == NULL)
        {
            continue;
        }
        sh("rm -rf '%s'/* '%s'/.[!.]*", s->tree, s->tree);
        sh("printf 'only\\n' > '%s/only.txt'", s->tree);
        CHECK(arc_save(s, &sv, &err), "%s: save nearly empty: %s", kinds[i], err != NULL ? err->message : "?");
        g_clear_error(&err);
        CHECK(ext_valid(arc), "%s: valid", kinds[i]);
        arc_saved_clear(&sv);
        /* now truly empty */
        sh("rm -f '%s/only.txt'", s->tree);
        sleep(1);
        CHECK(arc_save(s, &sv, &err), "%s: save empty: %s", kinds[i], err != NULL ? err->message : "?");
        g_clear_error(&err);
        CHECK(count_temps(work) == 0, "no temps");
        arc_saved_clear(&sv);
        arc_unref(s);
        g_free(work);
        g_free(model);
        g_free(arc);
    }
}

static void test_editor_temp_files(void)
{
    char *work = newdir("swp");
    char *model = g_strdup_printf("%s/model", work);
    char *arc = g_strdup_printf("%s/t.zip", work);
    ArcSession *s;
    GError *err = NULL;
    ArcDiff d;
    ArcSaved sv = { 0 };

    fresh_roots();
    make_model(model, FALSE);
    make_archive("zip", model, arc, "");
    s = arc_open(arc, NULL, NULL, NULL, &err);
    sh("touch '%s/.hello.txt.swp' '%s/hello.txt~' '%s/4913' '%s/.#hello.txt'", s->tree, s->tree, s->tree, s->tree);
    CHECK(arc_scan(s, &d, NULL) && !d.dirty, "swap files do not make it dirty");
    g_free(d.example);
    CHECK(arc_editors_active(s), "swap file means an editor is open");
    sh("printf 'z\\n' >> '%s/hello.txt'", s->tree);
    CHECK(arc_save(s, &sv, &err), "save");
    CHECK(sh("unzip -Z1 '%s' | grep -q -e swp -e '~' -e 4913 -e '#'", arc) != 0, "no editor files packed");
    CHECK(!arc_release_tree(s), "release refuses while an editor file exists");
    sh("rm -f '%s/.hello.txt.swp' '%s/.#hello.txt' '%s/hello.txt~' '%s/4913'", s->tree, s->tree, s->tree, s->tree);
    CHECK(arc_release_tree(s), "release works when clean");
    arc_saved_clear(&sv);
    arc_unref(s);
    g_free(work);
    g_free(model);
    g_free(arc);
}

static void test_reopen_rules(void)
{
    char *work = newdir("reopen");
    char *model = g_strdup_printf("%s/model", work);
    char *arc = g_strdup_printf("%s/t.zip", work);
    ArcSession *s;
    GError *err = NULL;
    ArcSaved sv = { 0 };
    char *hello;

    fresh_roots();
    make_model(model, FALSE);
    make_archive("zip", model, arc, "");
    s = arc_open(arc, NULL, NULL, NULL, &err);
    hello = g_build_filename(s->tree, "hello.txt", NULL);

    /* the tree was deleted behind our back while the session is live: opening again unpacks it again */
    {
        char *t2 = g_strdup(s->tree);
        ArcSession *s2;

        sh("rm -rf '%s'", t2);
        s2 = arc_open(arc, NULL, NULL, NULL, &err);
        CHECK(s2 == s && g_file_test(t2, G_FILE_TEST_IS_DIR) && tree_equals(s->tree, model), "tree restored for a live session");
        arc_unref(s2);
        g_free(t2);
    }
    /* same session twice */
    {
        ArcSession *s2 = arc_open(arc, NULL, NULL, NULL, &err);

        CHECK(s2 == s, "live session is shared");
        arc_unref(s2);
    }
    /* unsaved edits survive closing and reopening, even if the archive changed outside */
    sh("printf 'unsaved\\n' > '%s'", hello);
    arc_unref(s);
    sh("cd '%s' && printf 'external\\n' > ext.txt && zip -q '%s' ext.txt", model, arc);
    s = arc_open(arc, NULL, NULL, NULL, &err);
    CHECK(s != NULL && s->resumed, "dirty tree is reused");
    {
        char *c = NULL;

        g_file_get_contents(hello, &c, NULL, NULL);
        CHECK(g_strcmp0(c, "unsaved\n") == 0, "edit kept");
        g_free(c);
    }
    CHECK(arc_source_changed(s), "outside change noticed");
    CHECK(arc_save(s, &sv, &err), "save with conflict");
    CHECK(sv.copy && sv.path != NULL && strstr(sv.path, "(edited)") != NULL, "conflict goes to a copy: %s",
          sv.path != NULL ? sv.path : "-");
    CHECK(sv.path != NULL && ext_valid(sv.path), "copy valid");
    CHECK(sh("unzip -Z1 '%s' | grep -q ext.txt", arc) == 0, "original (with the outside change) untouched");
    CHECK(sh("unzip -p '%s' hello.txt | grep -q unsaved", sv.path) == 0, "copy has the edit");
    CHECK(!arc_source_changed(s), "session follows the copy");
    arc_saved_clear(&sv);
    /* next save goes to the copy with backup */
    sh("printf 'again\\n' >> '%s'", hello);
    sleep(1);
    CHECK(arc_save(s, &sv, &err) && !sv.copy && sv.backup != NULL, "second save is normal");
    arc_saved_clear(&sv);
    arc_unref(s);

    /* clean tree + archive changed outside: re-extracted */
    {
        char *arc2 = g_strdup_printf("%s/u.zip", work);
        char *c = NULL;

        make_archive("zip", model, arc2, "");
        s = arc_open(arc2, NULL, NULL, NULL, &err);
        arc_unref(s);
        sh("cd '%s' && printf 'outside\\n' > hello.txt && zip -q '%s' hello.txt", model, arc2);
        s = arc_open(arc2, NULL, NULL, NULL, &err);
        hello = g_build_filename(s->tree, "hello.txt", NULL);
        g_file_get_contents(hello, &c, NULL, NULL);
        CHECK(!s->resumed && g_strcmp0(c, "outside\n") == 0, "clean tree refreshed");
        g_free(c);
        arc_unref(s);
        g_free(arc2);
    }

    /* the archive was deleted: save recreates it at the same path, no overwrite of anything */
    {
        char *arc3 = g_strdup_printf("%s/v.tar.gz", work);
        gchar *chk = NULL;

        make_archive("targz", model, arc3, "");
        s = arc_open(arc3, NULL, NULL, NULL, &err);
        sh("printf 'q\\n' >> '%s/hello.txt'; rm -f '%s'", s->tree, arc3);
        CHECK(arc_save(s, &sv, &err), "save after delete");
        CHECK(g_file_test(arc3, G_FILE_TEST_EXISTS) && ext_valid(arc3), "recreated");
        g_free(chk);
        arc_saved_clear(&sv);
        arc_unref(s);
        g_free(arc3);
    }
    g_free(hello);
    g_free(work);
    g_free(model);
    g_free(arc);
}

static void test_verify_catches_damage(void)
{
    const char *kinds[] = { "t.tar", "tar", "t.zip", "zip", "t.tar.gz", "targz", NULL };

    for (int i = 0; kinds[i] != NULL; i += 2)
    {
        char *work = newdir("corrupt");
        char *model = g_strdup_printf("%s/model", work);
        char *arc = g_strdup_printf("%s/%s", work, kinds[i]);
        char *sha;
        ArcSession *s;
        GError *err = NULL;
        ArcSaved sv = { 0 };

        fresh_roots();
        make_model(model, FALSE);
        make_archive(kinds[i + 1], model, arc, "");
        sha = file_sha(arc);
        s = arc_open(arc, NULL, NULL, NULL, &err);
        sh("printf 'q\\n' >> '%s/hello.txt'", s->tree);
        g_setenv("MACGLASS_ARCHIVE_CORRUPT", "1", TRUE);
        CHECK(!arc_save(s, &sv, &err), "%s: damaged pack is refused", kinds[i]);
        CHECK(err != NULL && err->code == ARC_ERR_VERIFY, "%s: verify error (%s)", kinds[i],
              err != NULL ? err->message : "none");
        g_clear_error(&err);
        g_unsetenv("MACGLASS_ARCHIVE_CORRUPT");
        CHECK(g_strcmp0(sha, file_sha(arc)) == 0, "%s: original untouched", kinds[i]);
        CHECK(count_temps(work) == 0, "%s: temp removed", kinds[i]);
        {
            ArcDiff d;

            CHECK(arc_scan(s, &d, NULL) && d.dirty, "%s: edits still pending", kinds[i]);
            g_free(d.example);
        }
        CHECK(arc_save(s, &sv, &err), "%s: later save works", kinds[i]);
        CHECK(ext_valid(arc), "valid");
        arc_saved_clear(&sv);
        arc_unref(s);
        g_free(sha);
        g_free(work);
        g_free(model);
        g_free(arc);
    }
}

/* ---- hostile archives */
static void test_hostile(void)
{
    char *work = newdir("evil");
    char *outside = g_strdup_printf("%s/outside", work);
    ArcSession *s;
    GError *err = NULL;
    char *a;

    fresh_roots();
    g_mkdir_with_parents(outside, 0755);

    /* zip slip and absolute names */
    a = g_strdup_printf("%s/slip.zip", work);
    sh("python3 -I -c \"import zipfile,sys\n"
       "z=zipfile.ZipFile(sys.argv[1],'w')\n"
       "z.writestr('ok.txt','fine')\n"
       "z.writestr('../escape1.txt','bad')\n"
       "z.writestr('a/../../escape2.txt','bad')\n"
       "z.writestr('/tmp/escape3.txt','bad')\n"
       "z.close()\" '%s'", a);
    s = arc_open(a, NULL, NULL, NULL, &err);
    CHECK(s != NULL, "slip zip opens (entries skipped)");
    if (s != NULL)
    {
        char *p1 = g_strdup_printf("%s/escape1.txt", work);
        char *p2 = g_strdup_printf("%s/escape2.txt", work);

        CHECK(!g_file_test(p1, G_FILE_TEST_EXISTS) && !g_file_test(p2, G_FILE_TEST_EXISTS) &&
                  !g_file_test("/tmp/escape3.txt", G_FILE_TEST_EXISTS),
              "nothing written outside");
        CHECK(!s->editable && s->ro_reason != NULL, "unsafe archive is browse only");
        sh("printf 'x' >> '%s/ok.txt'", s->tree);
        {
            ArcSaved sv = { 0 };
            CHECK(!arc_save(s, &sv, &err) && err != NULL && err->code == ARC_ERR_READONLY, "save refused");
            g_clear_error(&err);
        }
        g_free(p1);
        g_free(p2);
        arc_unref(s);
        {
            /* a browse only session is never offered for recovery, whatever is in its tree */
            GPtrArray *o = arc_orphans();

            CHECK(o->len == 0, "browse only session is not an orphan");
            g_ptr_array_free(o, TRUE);
        }
    }
    g_free(a);

    /* symlink escape: link -> outside, then link/pwn */
    a = g_strdup_printf("%s/symesc.tar", work);
    sh("cd '%s' && rm -rf mk && mkdir mk && cd mk && ln -s '%s' link && printf 'pwn' > pwn.txt && "
       "tar -cf '%s' link && tar --transform='s,^pwn.txt,link/pwn.txt,' -rf '%s' pwn.txt",
       work, outside, a, a);
    s = arc_open(a, NULL, NULL, NULL, &err);
    {
        char *pw = g_strdup_printf("%s/pwn.txt", outside);

        CHECK(!g_file_test(pw, G_FILE_TEST_EXISTS), "no write through a symlink");
        g_free(pw);
    }
    CHECK(s == NULL || !s->editable, "symlink escape archive is not editable");
    if (s != NULL)
    {
        arc_unref(s);
    }
    g_clear_error(&err);
    g_free(a);

    /* duplicate names */
    a = g_strdup_printf("%s/dup.tar", work);
    sh("cd '%s' && rm -rf mk && mkdir mk && cd mk && printf one > f.txt && tar -cf '%s' f.txt && printf two2 > f.txt && "
       "tar -rf '%s' f.txt",
       work, a, a);
    s = arc_open(a, NULL, NULL, NULL, &err);
    CHECK(s != NULL && !s->editable, "duplicates make it browse only");
    if (s != NULL)
    {
        arc_unref(s);
    }
    g_free(a);

    /* hard link and fifo */
    a = g_strdup_printf("%s/hl.tar", work);
    sh("cd '%s' && rm -rf mk && mkdir mk && cd mk && printf one > f.txt && ln f.txt g.txt && tar -cf '%s' f.txt g.txt", work, a);
    s = arc_open(a, NULL, NULL, NULL, &err);
    CHECK(s != NULL && !s->editable, "hard links make it browse only");
    if (s != NULL)
    {
        arc_unref(s);
    }
    g_free(a);
    a = g_strdup_printf("%s/fifo.tar", work);
    sh("cd '%s' && rm -rf mk && mkdir mk && cd mk && mkfifo p && printf one > f.txt && tar -cf '%s' p f.txt", work, a);
    s = arc_open(a, NULL, NULL, NULL, &err);
    CHECK(s != NULL && !s->editable, "special files make it browse only");
    if (s != NULL)
    {
        arc_unref(s);
    }
    g_free(a);

    /* encrypted */
    a = g_strdup_printf("%s/enc.zip", work);
    sh("cd '%s' && rm -rf mk && mkdir mk && cd mk && printf secret > s.txt && zip -q -P pw '%s' s.txt", work, a);
    s = arc_open(a, NULL, NULL, NULL, &err);
    CHECK(s == NULL && err != NULL && err->code == ARC_ERR_ENCRYPTED, "encrypted zip refused (%s)",
          err != NULL ? err->message : "opened");
    g_clear_error(&err);
    g_free(a);

    /* truncated and garbage */
    a = g_strdup_printf("%s/trunc.tar.gz", work);
    sh("cd '%s' && rm -rf mk && mkdir mk && cd mk && head -c 400000 /dev/urandom > r.bin && tar -czf full.tgz r.bin && "
       "head -c 200000 full.tgz > '%s'",
       work, a);
    s = arc_open(a, NULL, NULL, NULL, &err);
    CHECK(s == NULL && err != NULL, "truncated archive refused");
    g_clear_error(&err);
    {
        char *tree = g_build_filename(arc_state_root(), "x", NULL);

        g_free(tree);
        CHECK(count_temps(work) == 0, "no temps");
    }
    g_free(a);
    a = g_strdup_printf("%s/garbage.zip", work);
    sh("head -c 5000 /dev/urandom > '%s'", a);
    s = arc_open(a, NULL, NULL, NULL, &err);
    CHECK(s == NULL && err != NULL && err->code == ARC_ERR_FORMAT, "garbage refused");
    g_clear_error(&err);
    g_free(a);
    /* no session tree is left behind for the failures */
    {
        GPtrArray *o = arc_orphans();

        CHECK(o->len == 0, "no orphan sessions from failed opens or browse only archives");
        g_ptr_array_free(o, TRUE);
    }
    g_free(outside);
    g_free(work);
}

static void test_listing(void)
{
    char *work = newdir("list");
    char *model = g_strdup_printf("%s/model", work);
    char *arc = g_strdup_printf("%s/t.tar.gz", work);
    GError *err = NULL;
    ArcListing *l;

    make_model(model, FALSE);
    make_archive("targz", model, arc, "");
    l = arc_list(arc, 3, 2000, &err);
    CHECK(l != NULL, "list");
    if (l != NULL)
    {
        CHECK(l->ents->len == 3 && l->truncated, "list is capped");
        CHECK(l->n_files == 7 && l->total_size > 300000, "counts (%ld files, %ld bytes)", (long)l->n_files,
              (long)l->total_size);
        CHECK(g_strcmp0(l->filter, "gzip") == 0, "filter name %s", l->filter != NULL ? l->filter : "-");
        arc_listing_free(l);
    }
    CHECK(arc_name_browsable("a.JAR") && arc_name_browsable("x.tar.gz") && arc_name_browsable("p.daedalus") &&
              !arc_name_browsable("a.txt") && !arc_name_browsable("zip") && !arc_name_browsable(".zip"),
          "names");
    g_free(work);
    g_free(model);
    g_free(arc);
}

/* ---- crash tests */
typedef void (*ChildFn)(void *);

static int run_child(ChildFn fn, void *data, const char *crash_point, int kill_after_us)
{
    pid_t pid = fork();
    int st = 0;

    if (pid == 0)
    {
        if (crash_point != NULL)
        {
            setenv("MACGLASS_ARCHIVE_CRASH", crash_point, 1);
        }
        fn(data);
        _exit(0);
    }
    if (kill_after_us >= 0)
    {
        usleep((useconds_t)kill_after_us);
        kill(pid, SIGKILL);
    }
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

typedef struct
{
    const char *arc;
    int edit; /* 1: apply_edit before saving */
} SaveJob;

static void child_edit_and_save(void *p)
{
    SaveJob *j = p;
    ArcSession *s = arc_open(j->arc, NULL, NULL, NULL, NULL);

    if (s == NULL)
    {
        _exit(10);
    }
    if (j->edit == 1)
    {
        apply_edit(s->tree);
    }
    _exit(arc_save(s, NULL, NULL) ? 0 : 11);
}

static void child_open_only(void *p)
{
    SaveJob *j = p;
    ArcSession *s = arc_open(j->arc, NULL, NULL, NULL, NULL);

    _exit(s != NULL ? 0 : 10);
}

static void test_crash_points(void)
{
    static const char *const points[] = { "pack_mid", "after_pack", "after_verify", "after_backup", "after_journal",
                                          "after_rename", "after_promote", NULL };
    static const int fixes[] = { 0, 2, 3, 4, 7, 8, -1 }; /* zip, tar, tar.gz, tar.bz2, 7z, daedalus */

    for (int fi = 0; fixes[fi] >= 0; fi++)
    {
        const Fix *f = &FIXES[fixes[fi]];

        for (int pi = 0; points[pi] != NULL; pi++)
        {
            const char *pt = points[pi];
            char *work = newdir("crash");
            char *model = g_strdup_printf("%s/model", work);
            char *model1 = g_strdup_printf("%s/model1", work);
            char *arc = g_strdup_printf("%s/%s", work, f->name);
            char *old_sha;
            SaveJob job = { arc, 1 };
            int rc;
            char *now_sha;
            gboolean is_new;
            gboolean is_old;
            GPtrArray *orph;
            gboolean after_rename = strcmp(pt, "after_rename") == 0 || strcmp(pt, "after_promote") == 0;

            fresh_roots();
            make_model(model, FALSE);
            if (g_str_has_suffix(f->name, ".daedalus"))
            {
                sh("rmdir '%s/empty'; rm -f '%s/link'", model, model);
            }
            sh("cp -a '%s' '%s'", model, model1);
            apply_edit(model1);
            make_archive(f->how, model, arc, "");
            old_sha = file_sha(arc);

            rc = run_child(child_edit_and_save, &job, pt, -1);
            CHECK(rc == 137, "%s@%s: child died at the crash point (rc=%d)", f->name, pt, rc);

            now_sha = file_sha(arc);
            is_old = g_strcmp0(now_sha, old_sha) == 0;
            is_new = !is_old && ext_valid(arc) && ext_equals(arc, model1);
            CHECK(is_old || is_new, "%s@%s: archive is old or new and valid", f->name, pt);
            CHECK(is_new == after_rename, "%s@%s: replaced exactly after the rename (new=%d)", f->name, pt, is_new);
            if (is_old)
            {
                CHECK(ext_valid(arc), "%s@%s: old still valid", f->name, pt);
            }

            orph = arc_orphans(); /* also tidies temp files */
            CHECK(count_temps(work) == 0, "%s@%s: temp files cleaned by recovery", f->name, pt);
            if (after_rename)
            {
                CHECK(orph->len == 0, "%s@%s: nothing left to recover (%u)", f->name, pt, orph->len);
            }
            else
            {
                CHECK(orph->len == 1, "%s@%s: one session needs recovery (%u)", f->name, pt, orph->len);
                if (orph->len == 1)
                {
                    ArcOrphan *o = g_ptr_array_index(orph, 0);
                    GError *err = NULL;
                    ArcSession *s;
                    ArcSaved sv = { 0 };

                    CHECK(!o->source_changed && o->diff.dirty, "%s@%s: orphan dirty, archive unchanged", f->name, pt);
                    s = arc_adopt(o->id, &err);
                    CHECK(s != NULL, "%s@%s: adopt", f->name, pt);
                    if (s != NULL)
                    {
                        CHECK(tree_equals(s->tree, model1), "%s@%s: staged edits intact", f->name, pt);
                        CHECK(arc_save(s, &sv, &err) && !sv.copy, "%s@%s: recovery save: %s", f->name, pt,
                              err != NULL ? err->message : "?");
                        CHECK(ext_valid(arc) && ext_equals(arc, model1), "%s@%s: recovered archive has all edits", f->name,
                              pt);
                        arc_saved_clear(&sv);
                        arc_unref(s);
                    }
                    g_clear_error(&err);
                }
            }
            g_ptr_array_free(orph, TRUE);
            CHECK(count_temps(work) == 0, "%s@%s: no temps at the end", f->name, pt);
            g_free(old_sha);
            g_free(now_sha);
            g_free(work);
            g_free(model);
            g_free(model1);
            g_free(arc);
        }
    }
}

static void test_crash_during_extract(void)
{
    char *work = newdir("xcrash");
    char *model = g_strdup_printf("%s/model", work);
    char *arc = g_strdup_printf("%s/t.zip", work);
    char *sha;
    SaveJob job;
    ArcSession *s;
    GError *err = NULL;

    fresh_roots();
    make_model(model, FALSE);
    make_archive("zip", model, arc, "");
    sha = file_sha(arc);
    job.arc = arc;
    job.edit = 0;
    CHECK(run_child(child_open_only, &job, "extract_mid", -1) == 137, "died during extraction");
    CHECK(g_strcmp0(sha, file_sha(arc)) == 0, "archive untouched");
    {
        GPtrArray *o = arc_orphans();

        CHECK(o->len == 0, "half extracted tree is not offered for recovery");
        g_ptr_array_free(o, TRUE);
    }
    s = arc_open(arc, NULL, NULL, NULL, &err);
    CHECK(s != NULL && tree_equals(s->tree, model), "open works afterwards");
    if (s != NULL)
    {
        arc_unref(s);
    }
    g_clear_error(&err);
    g_free(sha);
    g_free(work);
    g_free(model);
    g_free(arc);
}

static void child_fsize_limit(void *p)
{
    SaveJob *j = p;
    struct rlimit rl = { 60000, 60000 };
    ArcSession *s = arc_open(j->arc, NULL, NULL, NULL, NULL);
    GError *err = NULL;
    gboolean ok;

    if (s == NULL)
    {
        _exit(10);
    }
    signal(SIGXFSZ, SIG_IGN);
    setrlimit(RLIMIT_FSIZE, &rl);
    ok = arc_save(s, NULL, &err);
    _exit(ok ? 2 : 0);
}

static void test_write_failure(void)
{
    const char *kinds[] = { "t.zip", "zip", "t.tar.gz", "targz", "t.7z", "7z", NULL };

    for (int i = 0; kinds[i] != NULL; i += 2)
    {
        char *work = newdir("efbig");
        char *model = g_strdup_printf("%s/model", work);
        char *model1 = g_strdup_printf("%s/model1", work);
        char *arc = g_strdup_printf("%s/%s", work, kinds[i]);
        char *sha;
        ArcSession *s;
        GError *err = NULL;
        SaveJob job;
        ArcSaved sv = { 0 };

        fresh_roots();
        make_model(model, FALSE);
        sh("cp -a '%s' '%s'", model, model1);
        apply_edit(model1);
        make_archive(kinds[i + 1], model, arc, "");
        sha = file_sha(arc);
        s = arc_open(arc, NULL, NULL, NULL, &err);
        apply_edit(s->tree);
        arc_unref(s);
        job.arc = arc;
        job.edit = 0;
        CHECK(run_child(child_fsize_limit, &job, NULL, -1) == 0, "%s: save fails when the disk refuses writes", kinds[i]);
        CHECK(g_strcmp0(sha, file_sha(arc)) == 0, "%s: original intact after failed write", kinds[i]);
        CHECK(count_temps(work) == 0, "%s: temp removed after failed write", kinds[i]);
        s = arc_open(arc, NULL, NULL, NULL, &err);
        CHECK(s != NULL && s->resumed, "%s: edits still staged", kinds[i]);
        if (s != NULL)
        {
            CHECK(arc_save(s, &sv, &err), "%s: next save works", kinds[i]);
            CHECK(ext_equals(arc, model1), "%s: all edits in the archive", kinds[i]);
            arc_saved_clear(&sv);
            arc_unref(s);
        }
        g_free(sha);
        g_free(work);
        g_free(model);
        g_free(model1);
        g_free(arc);
    }
}

static void test_random_kills(void)
{
    const char *n = g_getenv("ARC_STRESS_N");
    int rounds = n != NULL ? atoi(n) : 6;
    const char *kinds[] = { "t.zip", "zip", "t.tar.gz", "targz", NULL };

    for (int k = 0; kinds[k] != NULL; k += 2)
    {
        char *work = newdir("stress");
        char *model = g_strdup_printf("%s/model", work);
        char *model1 = g_strdup_printf("%s/model1", work);
        char *arc = g_strdup_printf("%s/%s", work, kinds[k]);
        char *old_sha;
        int new_count = 0;
        int old_count = 0;

        fresh_roots();
        make_model(model, TRUE);
        sh("cp -a '%s' '%s'", model, model1);
        apply_edit(model1);
        make_archive(kinds[k + 1], model, arc, "big.bin");
        old_sha = file_sha(arc);

        for (int r = 0; r < rounds; r++)
        {
            SaveJob job = { arc, 1 };
            int delay = (int)g_random_int_range(20000, 2600000);
            char *sha_now;
            GPtrArray *orph;
            GError *err = NULL;
            ArcSession *s;
            ArcSaved sv = { 0 };

            run_child(child_edit_and_save, &job, NULL, delay);
            sha_now = file_sha(arc);
            if (g_strcmp0(sha_now, old_sha) == 0)
            {
                old_count++;
                CHECK(ext_valid(arc), "%s: old archive valid after kill (%d us)", kinds[k], delay);
            }
            else
            {
                new_count++;
                CHECK(ext_valid(arc) && ext_equals(arc, model1), "%s: new archive complete after kill (%d us)", kinds[k], delay);
            }
            orph = arc_orphans();
            CHECK(orph->len <= 1, "at most one session to recover");
            g_ptr_array_free(orph, TRUE);
            CHECK(count_temps(work) == 0, "%s: no temps after recovery (%d us)", kinds[k], delay);
            /* whatever happened, opening and saving the edit again must end in the edited state */
            s = arc_open(arc, NULL, NULL, NULL, &err);
            CHECK(s != NULL, "%s: reopen after kill: %s", kinds[k], err != NULL ? err->message : "?");
            if (s != NULL)
            {
                if (!tree_equals(s->tree, model1))
                {
                    apply_edit(s->tree);
                }
                CHECK(arc_save(s, &sv, &err), "%s: save after kill: %s", kinds[k], err != NULL ? err->message : "?");
                CHECK(ext_valid(arc) && ext_equals(arc, model1), "%s: final archive has the edits", kinds[k]);
                arc_saved_clear(&sv);
                arc_unref(s);
            }
            g_clear_error(&err);
            g_free(sha_now);
            /* back to the start for the next round */
            sh("cd '%s' && rm -f '%s' && %s", work, arc, "true");
            make_archive(kinds[k + 1], model, arc, "big.bin");
            g_free(old_sha);
            old_sha = file_sha(arc);
            {
                /* the session of the old archive is stale now: drop it */
                GPtrArray *ids = NULL;

                (void)ids;
                sh("rm -rf '%s'/*", arc_state_root());
            }
        }
        fprintf(stderr, "  kill test %s: %d rounds, %d left the old archive, %d the new one\n", kinds[k], rounds,
                old_count, new_count);
        g_free(old_sha);
        g_free(work);
        g_free(model);
        g_free(model1);
        g_free(arc);
    }
}

/* ARC_TEST_SAMPLE=/path/to/file.daedalus : round trip a real file, in a copy */
static void test_sample(const char *src)
{
    char *work = newdir("sample");
    char *arc = g_strdup_printf("%s/sample.daedalus", work);
    char *sha0;
    ArcSession *s;
    GError *err = NULL;
    ArcSaved sv = { 0 };
    char *proj;

    fresh_roots();
    sh("cp '%s' '%s' && chmod 644 '%s'", src, arc, arc);
    sha0 = file_sha(arc);
    s = arc_open(arc, NULL, NULL, NULL, &err);
    CHECK(s != NULL && s->editable, "sample opens editable");
    if (s == NULL)
    {
        return;
    }
    proj = g_build_filename(s->tree, "project.json", NULL);
    sh("sed -i 's/\"name\": \"aethel\"/\"name\": \"aethel edited\"/' '%s'", proj);
    CHECK(arc_save(s, &sv, &err), "sample save: %s", err != NULL ? err->message : "?");
    CHECK(ext_valid(arc), "sample valid");
    CHECK(sh("python3 -I -c \"import zipfile,sys,json; z=zipfile.ZipFile(sys.argv[1]); "
             "print([i.filename for i in z.infolist()]); "
             "d=json.loads(z.read('project.json')); assert d['name']=='aethel edited'; "
             "json.loads(z.read('manifest.json')); json.loads(z.read('render.json'))\" '%s'", arc) == 0,
          "sample content ok");
    CHECK(sv.backup != NULL && g_strcmp0(file_sha(sv.backup), sha0) == 0, "sample backup is the original");
    arc_saved_clear(&sv);
    arc_unref(s);
    g_free(proj);
    g_free(arc);
    g_free(work);
    g_free(sha0);
}

int main(void)
{
    char *tmpl = g_strdup("/tmp/arcore-test-XXXXXX");

    setlocale(LC_ALL, "C.UTF-8");
    setenv("LC_ALL", "C.UTF-8", 1); /* external tools must agree on file name encoding */
    T = g_mkdtemp(tmpl);
    if (T == NULL)
    {
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; FIXES[i].name != NULL; i++)
    {
        test_basic(&FIXES[i]);
    }
    fprintf(stderr, "  basic round trips done\n");
    test_everything_deleted();
    test_editor_temp_files();
    test_reopen_rules();
    test_verify_catches_damage();
    test_hostile();
    test_listing();
    fprintf(stderr, "  safety checks done\n");
    if (g_getenv("ARC_TEST_SAMPLE") != NULL)
    {
        test_sample(g_getenv("ARC_TEST_SAMPLE"));
    }
    test_crash_points();
    fprintf(stderr, "  crash points done\n");
    test_crash_during_extract();
    test_write_failure();
    test_random_kills();
    fprintf(stderr, "arcore_test: %d checks, %d failed\n", tests, fails);
    if (fails == 0)
    {
        sh("rm -rf '%s'", T);
    }
    else
    {
        fprintf(stderr, "kept %s\n", T);
    }
    return fails == 0 ? 0 : 1;
}
