/* meta.c : photo metadata. "Metadata..." lists everything exiftool finds in a
 * file; "Remove Metadata" strips EXIF, GPS and the rest from photos (folders:
 * every photo inside, recursively). Both need exiftool. */
#include "fm.h"

#include <stdlib.h>
#include <string.h>

#define EXIFTOOL_HINT "exiftool is not installed. Install it with: sudo pacman -S perl-image-exiftool"

static gboolean have_exiftool(void)
{
    char *p = g_find_program_in_path("exiftool");
    gboolean ok = p != NULL;

    g_free(p);
    return ok;
}

static gboolean window_alive(FmWindow *w)
{
    return g_list_find(fm_windows(), w) != NULL;
}

/* ------------------------------------------------------------ viewer */
typedef struct
{
    FmWindow *w;
    GtkWidget *backdrop;
    GtkWidget *sw;
    GtkWidget *view;
} Viewer;

static Viewer *viewer_of(FmWindow *w)
{
    return g_object_get_data(G_OBJECT(fm_window_overlay(w)), "fm-meta");
}

gboolean fm_meta_active(FmWindow *w)
{
    return viewer_of(w) != NULL;
}

static void viewer_close(FmWindow *w)
{
    Viewer *v = viewer_of(w);

    if (v == NULL)
    {
        return;
    }
    GtkWidget *back = v->backdrop;

    g_object_set_data(G_OBJECT(fm_window_overlay(w)), "fm-meta", NULL); /* frees v */
    gtk_overlay_remove_overlay(GTK_OVERLAY(fm_window_overlay(w)), back);
    if (fm_window_current_tab(w) != NULL)
    {
        fm_tab_grab_focus(fm_window_current_tab(w));
    }
}

gboolean fm_meta_key(FmWindow *w, guint keyval)
{
    Viewer *v = viewer_of(w);

    if (v == NULL)
    {
        return FALSE;
    }
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(v->sw));
    double step = gtk_adjustment_get_step_increment(adj) * 3;
    double page = gtk_adjustment_get_page_size(adj) * 0.9;
    double val = gtk_adjustment_get_value(adj);

    switch (keyval)
    {
    case GDK_KEY_Escape:
    case GDK_KEY_space:
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
    case GDK_KEY_q:
        viewer_close(w);
        break;
    case GDK_KEY_Down:
    case GDK_KEY_j:
        gtk_adjustment_set_value(adj, val + step);
        break;
    case GDK_KEY_Up:
    case GDK_KEY_k:
        gtk_adjustment_set_value(adj, val - step);
        break;
    case GDK_KEY_Page_Down:
        gtk_adjustment_set_value(adj, val + page);
        break;
    case GDK_KEY_Page_Up:
        gtk_adjustment_set_value(adj, val - page);
        break;
    case GDK_KEY_Home:
        gtk_adjustment_set_value(adj, 0);
        break;
    case GDK_KEY_End:
        gtk_adjustment_set_value(adj, gtk_adjustment_get_upper(adj));
        break;
    default:
        break;
    }
    return TRUE; /* swallow everything while it is open */
}

static void on_close_clicked(GtkButton *b, gpointer data)
{
    viewer_close(data);
}

static void on_backdrop_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    FmWindow *w = data;
    Viewer *v = viewer_of(w);

    if (v == NULL)
    {
        return;
    }
    graphene_point_t pt = GRAPHENE_POINT_INIT((float)x, (float)y);
    graphene_rect_t r;
    GtkWidget *card = gtk_widget_get_first_child(v->backdrop);

    if (gtk_widget_compute_bounds(card, v->backdrop, &r) && !graphene_rect_contains_point(&r, &pt))
    {
        viewer_close(w);
    }
}

typedef struct
{
    FmWindow *w;
    GtkWidget *view; /* weak: checked through the viewer */
} Fill;

static void on_dump(gboolean ok, const char *out, gpointer data)
{
    Fill *f = data;
    Viewer *v = window_alive(f->w) ? viewer_of(f->w) : NULL;

    if (v != NULL && v->view == f->view)
    {
        GString *s = g_string_new(NULL);
        char **lines = g_strsplit(out != NULL ? out : "", "\n", -1);

        for (int i = 0; lines[i] != NULL; i++)
        {
            if (strstr(lines[i], "(Binary data") != NULL)
            {
                continue; /* thumbnails and previews: noise */
            }
            g_string_append(s, lines[i]);
            g_string_append_c(s, '\n');
        }
        g_strfreev(lines);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(v->view)),
                                 ok && s->len > 0 ? s->str : "No metadata found in this file.", -1);
        g_string_free(s, TRUE);
    }
    g_free(f);
}

void fm_meta_show(FmWindow *w, GFileInfo *info)
{
    GFile *f = fm_info_file(info);
    char *path = f != NULL ? g_file_get_path(f) : NULL;

    if (viewer_of(w) != NULL)
    {
        g_free(path);
        return;
    }
    if (path == NULL)
    {
        fm_toast(w, "Metadata only works on local files");
        return;
    }
    Viewer *v = g_new0(Viewer, 1);
    GtkWidget *back = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *titles = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *title = gtk_label_new(g_file_info_get_display_name(info));
    GtkWidget *sub = gtk_label_new("Metadata");
    GtkWidget *close = fm_glyph_button(MG_G_CLOSE, "Close (Escape)", "ql-close");
    GtkWidget *foot = gtk_label_new("Escape close   |   arrows and Page Up/Down scroll   |   text is selectable");

    v->w = w;
    v->backdrop = back;
    v->view = gtk_text_view_new();
    v->sw = gtk_scrolled_window_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(v->view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(v->view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(v->view), TRUE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(v->view), 14);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(v->view), 10);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(v->view), 10);
    gtk_widget_set_focusable(v->view, FALSE);
    gtk_widget_add_css_class(v->view, "ql-text");
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(v->sw), v->view);
    gtk_widget_set_focusable(v->sw, FALSE);
    gtk_widget_set_vexpand(v->sw, TRUE);
    gtk_widget_add_css_class(back, "ql-backdrop");
    gtk_widget_add_css_class(card, "ql-card");
    gtk_widget_set_hexpand(card, TRUE);
    gtk_widget_set_vexpand(card, TRUE);
    gtk_widget_set_margin_start(card, 120);
    gtk_widget_set_margin_end(card, 120);
    gtk_widget_set_margin_top(card, 40);
    gtk_widget_set_margin_bottom(card, 40);
    gtk_widget_add_css_class(title, "ql-title");
    gtk_widget_add_css_class(sub, "ql-sub");
    gtk_widget_add_css_class(foot, "ql-foot");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_label_set_xalign(GTK_LABEL(sub), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand(titles, TRUE);
    gtk_box_append(GTK_BOX(titles), title);
    gtk_box_append(GTK_BOX(titles), sub);
    gtk_widget_add_css_class(head, "ql-head");
    gtk_box_append(GTK_BOX(head), titles);
    gtk_box_append(GTK_BOX(head), close);
    g_signal_connect(close, "clicked", G_CALLBACK(on_close_clicked), w);
    gtk_box_append(GTK_BOX(card), head);
    gtk_box_append(GTK_BOX(card), v->sw);
    gtk_box_append(GTK_BOX(card), foot);
    gtk_box_append(GTK_BOX(back), card);
    GtkGesture *click = gtk_gesture_click_new();

    g_signal_connect(click, "pressed", G_CALLBACK(on_backdrop_pressed), w);
    gtk_widget_add_controller(back, GTK_EVENT_CONTROLLER(click));
    g_object_set_data_full(G_OBJECT(fm_window_overlay(w)), "fm-meta", v, g_free);
    gtk_overlay_add_overlay(GTK_OVERLAY(fm_window_overlay(w)), back);

    if (!have_exiftool())
    {
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(v->view)), EXIFTOOL_HINT, -1);
    }
    else
    {
        Fill *fill = g_new0(Fill, 1);
        const char *argv[] = { "exiftool", "-g1", "-a", "-s", "--", path, NULL };

        fill->w = w;
        fill->view = v->view;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(v->view)), "Reading...", -1);
        mg_run_argv(argv, on_dump, fill);
    }
    g_free(path);
}

/* ------------------------------------------------------------ remove */
/* exiftool can rewrite these in place; RAW is left out on purpose (the maker notes
 * are what a raw converter needs) and so is PDF (exiftool edits there are
 * reversible, which would only look like a purge) */
static const char *const EXIF_EXTS[] = { "jpg", "jpeg", "jpe", "png", "tif", "tiff", "webp", "heic", "heif",
                                         "avif", "gif", "jxl", "jp2", "mp4", "m4v", "m4a", "mov", "3gp",
                                         "3g2", NULL };
/* exiftool cannot write these, ffmpeg can rewrite them without re-encoding */
static const char *const FFMPEG_EXTS[] = { "mp3", "flac", "ogg", "oga", "opus", "wav", "mkv", "webm", "mka", NULL };

/* documents go through config/macglass/files-strip-docs.py (python3, plus qpdf for PDF) */
static const char *const DOC_EXTS[] = { "pdf", "docx", "docm", "dotx", "dotm", "xlsx", "xlsm", "xltx", "xltm",
                                        "pptx", "pptm", "potx", "potm", "ppsx", "ppsm", "odt", "ods", "odp",
                                        "odg", "odf", "ott", "ots", "otp", "otg", "svg", NULL };

static gboolean ext_in(const char *const *list, const char *name)
{
    const char *dot = name != NULL ? strrchr(name, '.') : NULL;

    if (dot == NULL || dot[1] == '\0')
    {
        return FALSE;
    }
    for (int i = 0; list[i] != NULL; i++)
    {
        if (g_ascii_strcasecmp(dot + 1, list[i]) == 0)
        {
            return TRUE;
        }
    }
    return FALSE;
}

static gboolean strippable_info(GFileInfo *info)
{
    if (fm_info_is_dir(info))
    {
        return TRUE;
    }
    const char *name = g_file_info_get_name(info);

    return ext_in(EXIF_EXTS, name) || ext_in(FFMPEG_EXTS, name) || ext_in(DOC_EXTS, name);
}

/* TRUE when the menu should offer "Remove Metadata" for this selection */
gboolean fm_meta_can_strip(GList *infos)
{
    for (GList *l = infos; l != NULL; l = l->next)
    {
        if (strippable_info(l->data))
        {
            return TRUE;
        }
    }
    return FALSE;
}

/* ffmpeg step: remux without metadata, chapters or cover art; one MGSTRIP line per file */
static const char FFMPEG_SCRIPT[] =
    "td=$(mktemp -d) || exit 1\n"
    "find \"$@\" -type f \\( -iname '*.mp3' -o -iname '*.flac' -o -iname '*.ogg' -o -iname '*.oga'"
    " -o -iname '*.opus' -o -iname '*.wav' -o -iname '*.mkv' -o -iname '*.webm' -o -iname '*.mka' \\)"
    " -exec sh -c '\n"
    "td=$1; shift\n"
    "for f; do\n"
    "  e=${f##*.}\n"
    "  t=\"$td/out.$e\"\n"
    "  case \"$e\" in mkv|MKV|webm|WEBM) maps=\"-map 0\" ;; *) maps=\"-map 0:a\" ;; esac\n"
    "  if ffmpeg -nostdin -loglevel error -y -i \"$f\" $maps -map_metadata -1 -map_chapters -1 -c copy"
    " -fflags +bitexact \"$t\" &&\n"
    "     chmod --reference=\"$f\" \"$t\" && touch -r \"$f\" \"$t\" && mv -f \"$t\" \"$f\"; then\n"
    "    echo MGSTRIP\n"
    "  else\n"
    "    rm -f \"$t\"\n"
    "  fi\n"
    "done' sh \"$td\" {} +\n"
    "rm -rf \"$td\"\n";

typedef struct
{
    FmWindow *w;
    GPtrArray *paths;
    int count;       /* files cleaned so far */
    int skipped;     /* files a step had to leave alone */
    char *hint;      /* why, for the toast */
    gboolean failed; /* a step reported an error and nothing was cleaned yet */
} StripReq;

static void strip_free(StripReq *r)
{
    g_ptr_array_free(r->paths, TRUE);
    g_free(r->hint);
    g_free(r);
}

static void strip_finish(StripReq *r)
{
    if (window_alive(r->w))
    {
        char *m;

        if (r->count == 0 && r->failed)
        {
            m = g_strdup("Could not remove metadata (run exiftool by hand to see why)");
        }
        else if (r->count == 0)
        {
            m = g_strdup("Nothing to clean here");
        }
        else
        {
            m = g_strdup_printf("Removed metadata from %d file%s", r->count, r->count == 1 ? "" : "s");
        }
        if (r->skipped > 0)
        {
            char *m2 = g_strdup_printf("%s, %d skipped%s%s", m, r->skipped, r->hint != NULL ? ": " : "",
                                       r->hint != NULL ? r->hint : "");

            g_free(m);
            m = m2;
        }
        fm_toast(r->w, m);
        g_free(m);
        fm_window_refresh_info(r->w);
    }
    strip_free(r);
}

static void run_docs_step(StripReq *r);

static void on_ffmpeg_done(gboolean ok, const char *out, gpointer data)
{
    StripReq *r = data;
    int n = 0;

    for (const char *p = out != NULL ? strstr(out, "MGSTRIP") : NULL; p != NULL; p = strstr(p + 1, "MGSTRIP"))
    {
        n++;
    }
    r->count += n;
    r->failed = r->failed || (!ok && n == 0);
    run_docs_step(r);
}

static void on_docs_done(gboolean ok, const char *out, gpointer data)
{
    StripReq *r = data;

    if (out != NULL)
    {
        char **lines = g_strsplit(out, "\n", -1);

        for (int i = 0; lines[i] != NULL; i++)
        {
            if (g_str_has_prefix(lines[i], "MGSTRIP "))
            {
                r->count++;
            }
            else if (g_str_has_prefix(lines[i], "MGSKIP "))
            {
                const char *why = strstr(lines[i], ": ");

                r->skipped++;
                if (r->hint == NULL && why != NULL)
                {
                    r->hint = g_strdup(why + 2);
                }
            }
        }
        g_strfreev(lines);
    }
    r->failed = r->failed || (!ok && r->count == 0 && r->skipped == 0);
    strip_finish(r);
}

/* where install.sh links the styles and helper files: $MACGLASS_CONFIG or ~/.config/macglass */
static char *config_file(const char *name)
{
    const char *cfg = g_getenv("MACGLASS_CONFIG");
    char *dir = (cfg != NULL && cfg[0] != '\0') ? g_strdup(cfg)
                                                : g_build_filename(g_get_user_config_dir(), "macglass", NULL);
    char *path = g_build_filename(dir, name, NULL);

    g_free(dir);
    return path;
}

static void run_docs_step(StripReq *r)
{
    char *script = config_file("files-strip-docs.py");

    if (!g_file_test(script, G_FILE_TEST_IS_REGULAR) || g_find_program_in_path("python3") == NULL)
    {
        g_free(script);
        strip_finish(r);
        return;
    }
    GPtrArray *argv = g_ptr_array_new();

    g_ptr_array_add(argv, (gpointer) "python3");
    g_ptr_array_add(argv, (gpointer) "-I");
    g_ptr_array_add(argv, script);
    for (guint i = 0; i < r->paths->len; i++)
    {
        g_ptr_array_add(argv, g_ptr_array_index(r->paths, i));
    }
    g_ptr_array_add(argv, NULL);
    mg_run_argv((const char *const *)argv->pdata, on_docs_done, r);
    g_ptr_array_free(argv, TRUE);
    g_free(script);
}

static void run_ffmpeg_step(StripReq *r)
{
    if (g_find_program_in_path("ffmpeg") == NULL)
    {
        run_docs_step(r);
        return;
    }
    GPtrArray *argv = g_ptr_array_new();

    g_ptr_array_add(argv, (gpointer) "sh");
    g_ptr_array_add(argv, (gpointer) "-c");
    g_ptr_array_add(argv, (gpointer)FFMPEG_SCRIPT);
    g_ptr_array_add(argv, (gpointer) "sh");
    for (guint i = 0; i < r->paths->len; i++)
    {
        g_ptr_array_add(argv, g_ptr_array_index(r->paths, i));
    }
    g_ptr_array_add(argv, NULL);
    mg_run_argv((const char *const *)argv->pdata, on_ffmpeg_done, r);
    g_ptr_array_free(argv, TRUE);
}

static void on_strip_done(gboolean ok, const char *out, gpointer data)
{
    StripReq *r = data;

    if (!window_alive(r->w))
    {
        strip_free(r);
        return;
    }
    const char *p = out != NULL ? strstr(out, " image files updated") : NULL;

    if (p != NULL)
    {
        const char *q = p;

        while (q > out && g_ascii_isdigit(q[-1]))
        {
            q--;
        }
        r->count = atoi(q);
    }
    r->failed = !ok && r->count == 0;
    run_ffmpeg_step(r);
}

static void on_strip_confirm(int button, const char *text, gboolean checked, gpointer data)
{
    StripReq *r = data;

    if (button != 1 || !window_alive(r->w))
    {
        strip_free(r);
        return;
    }
    GPtrArray *argv = g_ptr_array_new();

    g_ptr_array_add(argv, (gpointer) "exiftool");
    g_ptr_array_add(argv, (gpointer) "-r");
    for (int i = 0; EXIF_EXTS[i] != NULL; i++)
    {
        g_ptr_array_add(argv, (gpointer) "-ext");
        g_ptr_array_add(argv, (gpointer)EXIF_EXTS[i]);
    }
    /* -all= leaves a few plain IFD0 tags in TIFF, so the personal ones are named too */
    static const char *const more[] = {
        "-all=", "-XMP:all=", "-GPS:all=", "-IPTC:all=", "-Artist=", "-Copyright=", "-ImageDescription=",
        "-Make=", "-Model=", "-Software=", "-HostComputer=", "-DateTime=", "-DocumentName=",
        "-tagsfromfile", "@", "-Orientation", "-ICC_Profile", "-overwrite_original", "-P", "--", NULL
    };

    for (int i = 0; more[i] != NULL; i++)
    {
        g_ptr_array_add(argv, (gpointer)more[i]);
    }
    for (guint i = 0; i < r->paths->len; i++)
    {
        g_ptr_array_add(argv, g_ptr_array_index(r->paths, i));
    }
    g_ptr_array_add(argv, NULL);
    fm_toast(r->w, "Removing metadata...");
    mg_run_argv((const char *const *)argv->pdata, on_strip_done, r);
    g_ptr_array_free(argv, TRUE);
}

void fm_meta_strip(FmWindow *w, GList *files)
{
    static const char *const btns[] = { "Cancel", "Remove Metadata", NULL };

    if (!have_exiftool())
    {
        fm_toast(w, EXIFTOOL_HINT);
        return;
    }
    StripReq *r = g_new0(StripReq, 1);
    gboolean dirs = FALSE;

    r->w = w;
    r->paths = g_ptr_array_new_with_free_func(g_free);
    for (GList *l = files; l != NULL; l = l->next)
    {
        char *p = g_file_get_path(l->data);

        if (p != NULL)
        {
            GFileInfo *i = g_file_query_info(l->data, "standard::type", G_FILE_QUERY_INFO_NONE, NULL, NULL);

            dirs = dirs || (i != NULL && g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY);
            g_clear_object(&i);
            g_ptr_array_add(r->paths, p);
        }
    }
    if (r->paths->len == 0)
    {
        strip_free(r);
        fm_toast(w, "Metadata can only be removed from local files");
        return;
    }
    char *msg = g_strdup_printf(
        "This permanently removes EXIF, GPS, camera and all other metadata from %s%s. "
        "Rotation and the color profile are kept. Cleaned: photos (JPEG, PNG, TIFF, WebP, HEIC, GIF), "
        "MP4/MOV, audio and MKV/WebM (needs ffmpeg), and documents: PDF (needs qpdf), Word, Excel, "
        "PowerPoint, OpenDocument and SVG, including author names and comment authors. "
        "RAW files are left alone. This cannot be undone.",
        r->paths->len == 1 ? "the selected item" : "the selected items",
        dirs ? " and everything inside folders, recursively" : "");

    fm_sheet(w, "Remove all metadata?", msg, NULL, FALSE, NULL, btns, 1, on_strip_confirm, r);
    g_free(msg);
}
