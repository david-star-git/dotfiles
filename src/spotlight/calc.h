#ifndef MG_CALC_H
#define MG_CALC_H

#include <glib.h>

/* Evaluate a small arithmetic expression: + - * / % ^, parentheses,
 * pi, e and sqrt sin cos tan ln log abs round floor ceil.
 * Returns TRUE and fills *out when text is a calculation (it must contain an
 * operator or a function, a bare number is not one). */
gboolean mg_calc(const char *text, double *out);

/* Format a result without trailing zeros. Caller frees. */
char *mg_calc_format(double value);

#endif
