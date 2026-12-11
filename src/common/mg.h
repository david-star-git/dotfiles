/* mg.h : shared helpers for the macglass shell surfaces (Spotlight and the
 * Control Panel). Kept small on purpose: async subprocesses, CSS loading and a
 * layer-shell window factory. */
#ifndef MG_H
#define MG_H

#include <gtk/gtk.h>
#include <gtk4-layer-shell.h>

#include "glyphs.h"

/* Called when a subprocess exits. out is its merged stdout+stderr (never NULL),
 * ok is true when it exited with status 0. */
typedef void (*MgRunDone)(gboolean ok, const char *out, gpointer user);

/* Run argv without blocking the UI. done may be NULL. argv ends with NULL. */
void mg_run_argv(const char *const *argv, MgRunDone done, gpointer user);

/* Same, with a NULL-terminated list of arguments. */
void mg_run(MgRunDone done, gpointer user, const char *first, ...) G_GNUC_NULL_TERMINATED;

/* Start a program that outlives the call: no pipes, reaped automatically. */
void mg_spawn(const char *first, ...) G_GNUC_NULL_TERMINATED;

/* Run a helper from the shared script directory ($MACGLASS_SCRIPTS or
 * ~/.config/eww/scripts), for example mg_script("status.sh", "wifi", NULL). */
void mg_script(MgRunDone done, gpointer user, const char *name, ...) G_GNUC_NULL_TERMINATED;

/* Path inside the script directory. Caller frees. */
char *mg_script_path(const char *name);

/* Make GTK predictable (Adwaita dark, no animations override), then load
 * palette.css and the given stylesheet from the macglass config directory. */
void mg_style_init(const char *stylesheet);

/* Full-screen transparent layer-shell window on the overlay layer, with
 * exclusive keyboard. The caller adds one child and handles click-outside. */
GtkWindow *mg_overlay_new(GtkApplication *app, const char *ns);

/* Label drawn in the Nerd Font symbol face. */
GtkWidget *mg_glyph(const char *glyph, const char *css_class);

/* TRUE when the point (in window coordinates) is outside widget. */
gboolean mg_point_outside(GtkWidget *widget, GtkWidget *root, double x, double y);

/* Current time in milliseconds, monotonic. */
gint64 mg_now_ms(void);

/* Height of the first monitor in pixels (fallback 1080). */
int mg_monitor_height(void);

#endif
