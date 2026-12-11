#include "calc.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    const char *p;
    gboolean ok;
    gboolean used_op;
} Parser;

static double parse_expr(Parser *ps);

static void skip_ws(Parser *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t')
    {
        ps->p++;
    }
}

static gboolean eat(Parser *ps, char c)
{
    skip_ws(ps);
    if (*ps->p == c)
    {
        ps->p++;
        return TRUE;
    }
    return FALSE;
}

static double apply_func(Parser *ps, const char *name, double x)
{
    if (strcmp(name, "sqrt") == 0)
    {
        return sqrt(x);
    }
    if (strcmp(name, "sin") == 0)
    {
        return sin(x);
    }
    if (strcmp(name, "cos") == 0)
    {
        return cos(x);
    }
    if (strcmp(name, "tan") == 0)
    {
        return tan(x);
    }
    if (strcmp(name, "ln") == 0)
    {
        return log(x);
    }
    if (strcmp(name, "log") == 0)
    {
        return log10(x);
    }
    if (strcmp(name, "abs") == 0)
    {
        return fabs(x);
    }
    if (strcmp(name, "round") == 0)
    {
        return round(x);
    }
    if (strcmp(name, "floor") == 0)
    {
        return floor(x);
    }
    if (strcmp(name, "ceil") == 0)
    {
        return ceil(x);
    }
    ps->ok = FALSE;
    return 0;
}

static double parse_primary(Parser *ps)
{
    skip_ws(ps);

    if (*ps->p == '(')
    {
        ps->p++;
        double v = parse_expr(ps);
        if (!eat(ps, ')'))
        {
            ps->ok = FALSE;
        }
        return v;
    }

    if (isdigit((unsigned char)*ps->p) || *ps->p == '.')
    {
        char *end = NULL;
        double v = g_ascii_strtod(ps->p, &end);

        if (end == ps->p)
        {
            ps->ok = FALSE;
            return 0;
        }
        ps->p = end;
        return v;
    }

    if (isalpha((unsigned char)*ps->p))
    {
        char name[16];
        size_t n = 0;

        while (isalpha((unsigned char)*ps->p) && n < sizeof(name) - 1)
        {
            name[n++] = (char)tolower((unsigned char)*ps->p++);
        }
        name[n] = '\0';

        if (strcmp(name, "pi") == 0)
        {
            return M_PI;
        }
        if (strcmp(name, "e") == 0)
        {
            return M_E;
        }
        if (eat(ps, '('))
        {
            double x = parse_expr(ps);

            if (!eat(ps, ')'))
            {
                ps->ok = FALSE;
            }
            ps->used_op = TRUE;
            return apply_func(ps, name, x);
        }
    }

    ps->ok = FALSE;
    return 0;
}

static double parse_unary(Parser *ps)
{
    skip_ws(ps);
    if (*ps->p == '-')
    {
        ps->p++;
        return -parse_unary(ps);
    }
    if (*ps->p == '+')
    {
        ps->p++;
        return parse_unary(ps);
    }
    return parse_primary(ps);
}

static double parse_power(Parser *ps)
{
    double base = parse_unary(ps);

    if (eat(ps, '^'))
    {
        ps->used_op = TRUE;
        return pow(base, parse_power(ps));
    }
    return base;
}

static double parse_term(Parser *ps)
{
    double v = parse_power(ps);

    for (;;)
    {
        if (eat(ps, '*'))
        {
            ps->used_op = TRUE;
            v *= parse_power(ps);
        }
        else if (eat(ps, '/'))
        {
            ps->used_op = TRUE;
            double d = parse_power(ps);

            if (d == 0)
            {
                ps->ok = FALSE;
                return 0;
            }
            v /= d;
        }
        else if (eat(ps, '%'))
        {
            ps->used_op = TRUE;
            double d = parse_power(ps);

            if (d == 0)
            {
                ps->ok = FALSE;
                return 0;
            }
            v = fmod(v, d);
        }
        else
        {
            return v;
        }
    }
}

static double parse_expr(Parser *ps)
{
    double v = parse_term(ps);

    for (;;)
    {
        if (eat(ps, '+'))
        {
            ps->used_op = TRUE;
            v += parse_term(ps);
        }
        else if (eat(ps, '-'))
        {
            ps->used_op = TRUE;
            v -= parse_term(ps);
        }
        else
        {
            return v;
        }
    }
}

gboolean mg_calc(const char *text, double *out)
{
    Parser ps = { text, TRUE, FALSE };
    double v;

    if (text == NULL || text[0] == '\0')
    {
        return FALSE;
    }
    v = parse_expr(&ps);
    skip_ws(&ps);
    if (!ps.ok || *ps.p != '\0' || !ps.used_op || !isfinite(v))
    {
        return FALSE;
    }
    *out = v;
    return TRUE;
}

char *mg_calc_format(double value)
{
    char *s = g_strdup_printf("%.10g", value);

    return s;
}
