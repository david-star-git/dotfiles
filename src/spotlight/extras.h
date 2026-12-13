/* extras.h : web search keywords, system actions and currency rates for
 * Spotlight. Settings come from ~/.config/macglass/spotlight.conf (optional). */
#ifndef MG_EXTRAS_H
#define MG_EXTRAS_H

#include <glib.h>

typedef struct
{
    const char *title;
    const char *keywords; /* '|' separated phrases, lower case */
    const char *glyph;
    const char *command;  /* run with sh -c */
    gboolean confirm;     /* needs a second Return */
} ExAction;

/* Load the config and the cached currency rates. */
void ex_init(void);

/* Refresh the rates in the background when the cached copy is older than
 * 24 hours. changed runs on the main loop after new rates arrived. */
void ex_rates_refresh(void (*changed)(void));

/* "Rates of Dec 12" for the hint of a currency result, caller frees. */
char *ex_rates_hint(void);

/* "yt lofi beats" -> title 'Search YouTube for "lofi beats"', hint "yt". */
gboolean ex_web_keyword(const char *q, char **title, char **hint, char **url);

/* The row at the end of a plain search. NULL results when disabled. */
gboolean ex_web_fallback(const char *q, char **title, char **hint, char **url);

/* A typed address: https://example.com or www.example.com */
gboolean ex_web_address(const char *q, char **title, char **url);

/* System actions. */
guint ex_action_count(void);
const ExAction *ex_action(guint i);
gboolean ex_action_match(guint i, const char *query_casefolded);

#endif
