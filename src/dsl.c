/* dsl.c — parser for the verbatim-ggplot2 DSL subset.
 *
 *   expr  := data ('+' term)*
 *   data  := path            (first term; anything not followed by '(')
 *   term  := NAME '(' args ')'
 *
 * Supported: aes() with positional x,y and named x/y/colour/color,
 * values IDENT or factor(IDENT); geom_point(); labs(title/x/y/colour=
 * "string"); facet_wrap(~var); facet_grid(row ~ col). Anything else
 * errors with the supported subset listed, so unimplemented ggplot is a
 * clear "not yet" rather than a syntax error. */
#include "cinderplot.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *s; char *err; } P;

static void skip_ws(P *p) { while (isspace((unsigned char)*p->s)) p->s++; }

static int fail(P *p, const char *fmt, const char *a) {
    snprintf(p->err, CP_ERRLEN, fmt, a);
    return -1;
}

/* identifier: letters, digits, '_', '.' (R-style column names). Bytes >= 0x80
 * are accepted too, so a UTF-8 header ("β-value" minus the hyphen, "μ") can be
 * named bare; the parser only ever looks for ASCII punctuation, so multi-byte
 * sequences pass through intact. */
static char *ident(P *p) {
    skip_ws(p);
    const char *s = p->s;
    while (isalnum((unsigned char)*p->s) || *p->s == '_' || *p->s == '.'
           || (unsigned char)*p->s >= 0x80) p->s++;
    if (p->s == s) return NULL;
    return strndup(s, p->s - s);
}

/* column name: an identifier, or R's `backtick quoted` form for names with
 * spaces, hyphens or anything else the bare form cannot carry. */
static char *colname(P *p) {
    skip_ws(p);
    if (*p->s != '`') return ident(p);
    const char *s = ++p->s;
    while (*p->s && *p->s != '`') p->s++;
    if (*p->s != '`' || p->s == s) {
        snprintf(p->err, CP_ERRLEN, "unterminated or empty `backtick` column name near \"%.20s\"", s);
        return NULL;
    }
    char *out = strndup(s, p->s - s);
    p->s++;
    return out;
}

/* TRUE/true/T/1 and FALSE/false/F/0, the same everywhere a boolean is read;
 * a quoted spelling is accepted too. Returns -1 when the token is not one. */
/* new_scale_fill(): file the fill scale state given so far and start afresh */
static void fillseg_snapshot(PlotSpec *spec, struct FillSeg *g) {
    memset(g, 0, sizeof *g);
    g->fill = spec->fill; g->has_fill = spec->has_fill;
    if (spec->has_manual && spec->manual_fill) {
        g->has_man = 1; g->n_man = spec->n_manual;
        memcpy(g->man, spec->manual_cols, sizeof g->man);
        memcpy(g->man_names, spec->manual_names, sizeof g->man_names);
    }
    g->identity = spec->identity_scale;
    g->title = spec->lab_fill;
    memset(&spec->fill, 0, sizeof spec->fill); spec->has_fill = 0;
    spec->has_manual = 0; spec->n_manual = 0; spec->identity_scale = 0;
    spec->lab_fill = NULL; spec->brewer_disc = NULL;
}

static int parse_bool(P *p, int *out) {
    skip_ws(p);
    const char *save = p->s;
    char *v = NULL;
    if (*p->s == '"' || *p->s == '\'') {
        p->s++;
        const char *s = p->s;
        while (*p->s && *p->s != save[0]) p->s++;
        if (*p->s != save[0]) { p->s = save; return -1; }
        v = strndup(s, p->s - s);
        p->s++;
    } else v = ident(p);
    if (!v) { p->s = save; return -1; }
    int r = 0;
    if (!strcmp(v, "TRUE") || !strcmp(v, "true") || !strcmp(v, "T") || !strcmp(v, "1")) *out = 1;
    else if (!strcmp(v, "FALSE") || !strcmp(v, "false") || !strcmp(v, "F") || !strcmp(v, "0")) *out = 0;
    else { r = -1; p->s = save; }
    free(v);
    return r;
}

static int expect(P *p, char c) {
    skip_ws(p);
    if (*p->s != c) {
        char buf[64];
        snprintf(buf, sizeof buf, "expected '%c' near \"%.20s\"", c, p->s);
        return fail(p, "%s", buf);
    }
    p->s++;
    return 0;
}

/* "double" or 'single' quoted, R accepting both; the closer matches the
 * opener, so an apostrophe inside "..." is ordinary text. */
static char *string_lit(P *p) {
    skip_ws(p);
    if (*p->s != '"' && *p->s != '\'') return NULL;
    char q = *p->s++;
    size_t cap = strlen(p->s) + 1, n = 0;
    char *out = cp_xmalloc(cap);
    while (*p->s && *p->s != q) {
        if (*p->s == '\\' && p->s[1]) {
            p->s++;
            if (*p->s == 'n') out[n++] = '\n';
            else if (*p->s == 't') out[n++] = '\t';
            else out[n++] = *p->s;
            p->s++;
        } else out[n++] = *p->s++;
    }
    if (*p->s != q) { free(out); return NULL; }
    p->s++;
    out[n] = 0;
    return out;
}

static int is_quote(P *p) { skip_ws(p); return *p->s == '"' || *p->s == '\''; }

/* option value that may be bare or quoted: cluster=both and cluster="both"
 * both read, as scales=free / scales="free" already did. */
static char *word(P *p) { return is_quote(p) ? string_lit(p) : ident(p); }

/* legend.title.position= / guide_legend(title.position=): "top" or
 * "left"; ggplot2's "right" and "bottom" are refused by name */
static int parse_title_pos(P *p, PlotSpec *spec, const char *what) {
    char *v = word(p);
    if (!v) return fail(p, "%s expects \"top\" or \"left\"", what);
    if (!strcmp(v, "top")) spec->legend_title_pos = 't';
    else if (!strcmp(v, "left")) spec->legend_title_pos = 'l';
    else {
        char msg[CP_ERRLEN];
        snprintf(msg, sizeof msg, "%s \"%s\" is not implemented: \"top\" and "
                 "\"left\" are", what, v);
        free(v);
        return fail(p, "%s", msg);
    }
    free(v);
    return 0;
}

/* raw value token: filename or bare word (until , ) or whitespace) */
static char *raw_token(P *p);
static int parse_lim_pair(P *p, const char *fn, double *lo, double *hi);
static int parse_colour_values(P *p, Col *cols, char **names, int cap, int *n,
                               const char *what);

/* levels=c("a", "b", ...) — an explicit discrete order. Elements may be quoted
 * or bare (so numeric levels read as c(8, 4, 6)); they are matched against the
 * factor's level labels at render time. Leaves *out owning the strings. */
/* unit(n, "pt"|"mm"|"cm"|"in"|"lines") -> points. "lines" is grid's 12 pt
 * font at line height 1.2 (14.4 pt), the context ggplot's legend.key.size
 * of unit(1.2, "lines") resolves in. */
static int parse_unit_pt(P *p, const char *key, double *out) {
    skip_ws(p);
    char *f = ident(p);
    if (!f || strcmp(f, "unit") || expect(p, '(')) {
        free(f);
        return fail(p, "theme(%s=) expects unit(n, \"pt\"), with pt, mm, cm, in "
                    "or lines", key);
    }
    free(f);
    skip_ws(p);
    char *end;
    double v = strtod(p->s, &end);
    if (end == p->s || !isfinite(v) || v < 0)
        return fail(p, "unit() expects a number >= 0 near \"%.20s\"", p->s);
    p->s = end;
    if (expect(p, ',')) return fail(p, "unit() needs a unit: unit(n, \"pt\")%s", "");
    char *u = string_lit(p);
    if (!u) u = ident(p);
    if (!u) return fail(p, "unit() needs a unit: pt, mm, cm, in or lines%s", "");
    double k;
    if (!strcmp(u, "pt") || !strcmp(u, "points")) k = 72.0 / 72.27;
    else if (!strcmp(u, "bigpts")) k = 1;
    else if (!strcmp(u, "mm")) k = 72.0 / 25.4;
    else if (!strcmp(u, "cm")) k = 72.0 / 2.54;
    else if (!strcmp(u, "in") || !strcmp(u, "inches")) k = 72.0;
    else if (!strcmp(u, "lines")) k = 12 * 1.2;
    else { int r = fail(p, "unit \"%s\" is not implemented; use pt, mm, cm, in "
                        "or lines", u); free(u); return r; }
    free(u);
    if (expect(p, ')')) return -1;
    *out = v * k;
    return 0;
}

/* facet_*(space=): ggplot2's "fixed", "free_x", "free_y", "free" -- panel
 * widths (free_x) and heights (free_y) proportional to the axis range */
static int parse_space(P *p, PlotSpec *spec) {
    char *v = string_lit(p);
    if (!v) v = ident(p);
    if (!v) return fail(p, "space= expects fixed, free_x, free_y, or free", "");
    if (!strcmp(v, "fixed")) { spec->space_x = 0; spec->space_y = 0; }
    else if (!strcmp(v, "free_x")) { spec->space_x = 1; spec->space_y = 0; }
    else if (!strcmp(v, "free_y")) { spec->space_x = 0; spec->space_y = 1; }
    else if (!strcmp(v, "free")) { spec->space_x = 1; spec->space_y = 1; }
    else { int r = fail(p, "space=%s invalid; use fixed, free_x, free_y, or free", v);
           free(v); return r; }
    free(v);
    return 0;
}

static int parse_levels(P *p, char ***out, int *n) {
    skip_ws(p);
    if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
    else return fail(p, "levels= expects c(\"a\", \"b\", ...)", "");
    int cap = 0;
    *out = NULL; *n = 0;
    for (;;) {
        skip_ws(p);
        if (*p->s == ')') { p->s++; break; }
        char *v = raw_token(p);
        if (!v || !*v) { free(v); return fail(p, "bad value in levels=c(...)", ""); }
        if (*n == cap) { cap = cap ? cap * 2 : 8; *out = cp_xrealloc(*out, cap * sizeof(char *)); }
        (*out)[(*n)++] = v;
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        if (*p->s == ')') { p->s++; break; }
        return fail(p, "expected , or ) in levels=c(...)", "");
    }
    if (*n == 0) return fail(p, "levels=c() is empty", "");
    return 0;
}

/* one side of a facet_grid() formula: a column, ".", or factor(col,
 * levels=c(...)) -- the level order a TSV cannot carry, as in R */
static char *grid_side(P *p, char ***lev, int *nlev) {
    skip_ws(p);
    if (strncmp(p->s, "factor(", 7)) return colname(p);
    p->s += 7;
    char *c = colname(p);
    if (!c) return NULL;
    skip_ws(p);
    if (*p->s == ',') {
        p->s++;
        char *key = ident(p);
        if (!key || strcmp(key, "levels") || expect(p, '=')) {
            free(key); free(c);
            fail(p, "factor() supports only levels=c(...)%s", "");
            return NULL;
        }
        free(key);
        if (parse_levels(p, lev, nlev)) { free(c); return NULL; }
    }
    if (expect(p, ')')) { free(c); return NULL; }
    return c;
}

/* c("a"="A", "b"="B") or c("A", "B"): names NULL where none was given */
static int parse_named_strs(P *p, char ***names, char ***vals, int *n, const char *what) {
    skip_ws(p);
    if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
    else return fail(p, "%s= expects c(...)", what);
    int cap = 0;
    *names = NULL; *vals = NULL; *n = 0;
    for (;;) {
        skip_ws(p);
        if (*p->s == ')') { p->s++; break; }
        /* a bare name is an identifier ending at its `=`; anything else
         * (quoted, or a bare value) is read as a token */
        const char *save = p->s;
        char *a = is_quote(p) ? string_lit(p) : ident(p);
        skip_ws(p);
        char *nm = NULL, *v = a;
        if (a && *p->s == '=' && p->s[1] != '=') {
            p->s++;
            nm = a;
            v = raw_token(p);
            if (!v) return fail(p, "bad value in %s=c(...)", what);
        } else if (!a || (*p->s != ',' && *p->s != ')')) {
            free(a);
            p->s = save;
            v = raw_token(p);
            if (!v) return fail(p, "bad value in %s=c(...)", what);
        }
        if (*n == cap) {
            cap = cap ? cap * 2 : 8;
            *names = cp_xrealloc(*names, cap * sizeof(char *));
            *vals = cp_xrealloc(*vals, cap * sizeof(char *));
        }
        (*names)[*n] = nm; (*vals)[*n] = v; (*n)++;
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        if (*p->s == ')') { p->s++; break; }
        return fail(p, "expected , or ) in %s=c(...)", what);
    }
    return 0;
}

/* value in aes: IDENT or factor(IDENT[, levels=c(...)]); fills entry incl.
 * source text */
/* The R idioms a ggplot2 habit reaches for inside aes() that have no
 * equivalent here. Each gets a message naming the cinderplot spelling, since
 * the bare "expected ')'" they used to produce reads as a syntax slip. */
static int aes_r_idiom(P *p, const char *id) {
    skip_ws(p);
    if (*p->s == '(') {
        if (!strcmp(id, "as.factor") || !strcmp(id, "as.character") || !strcmp(id, "as.ordered"))
            return fail(p, "aes(): %s() is not implemented; use factor(col) (add levels=c(...) for an order)", id);
        if (!strcmp(id, "fct_relevel")
            || !strcmp(id, "fct_rev") || !strcmp(id, "fct_infreq") || !strcmp(id, "forcats"))
            return fail(p, "aes(): %s() is not implemented; order the levels explicitly "
                        "with factor(col, levels=c(\"a\", \"b\", ...))", id);
        if (!strcmp(id, "log10") || !strcmp(id, "log2") || !strcmp(id, "log") || !strcmp(id, "log1p")
            || !strcmp(id, "sqrt") || !strcmp(id, "exp") || !strcmp(id, "abs") || !strcmp(id, "scale"))
            return fail(p, "aes(): %s() inside aes() is not implemented; use "
                        "scale_x_log10()/scale_y_log10() for a log axis, or add the "
                        "transformed column to the data (e.g. with tabl mutate)", id);
        if (!strcmp(id, "as.numeric") || !strcmp(id, "as.integer") || !strcmp(id, "as.double"))
            return fail(p, "aes(): %s() is not implemented; a numeric column is read as "
                        "numeric already -- check the column for non-numeric cells", id);
        if (!strcmp(id, "paste") || !strcmp(id, "paste0") || !strcmp(id, "interaction")
            || !strcmp(id, "sprintf") || !strcmp(id, "round") || !strcmp(id, "format")
            || !strcmp(id, "ifelse") || !strcmp(id, "cut"))
            return fail(p, "aes(): %s() is not implemented; add the derived column "
                        "to the data (e.g. with tabl mutate) and map it", id);
        return fail(p, "aes(): `%s()` is not a mapping; only a column name or "
                    "factor(col) is accepted here", id);
    }
    if (strchr("+-*/^%", *p->s) && p->s[1] != '=')
        return fail(p, "aes(): arithmetic (%.12s...) inside aes() is not implemented; "
                    "add the computed column to the data (e.g. with tabl mutate) and map it",
                    p->s);
    return 0;
}

static int aes_value(P *p, AesEntry *e) {
    const char *start;
    skip_ws(p);
    start = p->s;
    if (is_quote(p))
        return fail(p, "aes() maps a column name, not a string, near \"%.20s\"; "
                    "for a `name with spaces` use backticks", p->s);
    char *id = colname(p);
    if (!id) return *p->err ? -1 : fail(p, "expected a column name near \"%.20s\"", p->s);
    int is_reorder = !strcmp(id, "reorder") || !strcmp(id, "fct_reorder");
    if (strcmp(id, "factor") && !is_reorder && aes_r_idiom(p, id)) return -1;
    if (is_reorder) {
        /* reorder(col, by[, FUN=mean]) is base R: the default summary is the
         * mean. fct_reorder(col, by[, .fun=median][, .desc=]) is forcats: the
         * default is the median. A leading minus on `by` sorts largest
         * first, as reorder(x, -v) does in R. */
        int fct = id[0] == 'f';
        if (expect(p, '(')) return -1;
        e->col = colname(p);
        if (!e->col) return *p->err ? -1 : fail(p, "expected a column name in reorder() near \"%.20s\"", p->s);
        skip_ws(p);
        if (expect(p, ','))
            return fail(p, "%s() needs the column to order by: reorder(col, value)", id);
        skip_ws(p);
        if (*p->s == '-') { e->reorder_desc = 1; p->s++; }
        e->reorder_by = colname(p);
        if (!e->reorder_by)
            return *p->err ? -1 : fail(p, "expected the column to order by in reorder() near \"%.20s\"", p->s);
        e->reorder_fun = fct ? RF_MEDIAN : RF_MEAN;
        skip_ws(p);
        while (*p->s == ',') {
            p->s++;
            skip_ws(p);
            const char *save = p->s;
            char *key = ident(p);
            skip_ws(p);
            if (key && *p->s == '=' && p->s[1] != '=') p->s++;
            else { p->s = save; free(key); key = strdup(fct ? ".fun" : "FUN"); }
            if (!strcmp(key, "FUN") || !strcmp(key, ".fun") || !strcmp(key, ".f")) {
                char *f = ident(p);
                if (!f) { free(key); return fail(p, "%s(): FUN= expects mean, median, sum, length, max or min", id); }
                if (!strcmp(f, "mean")) e->reorder_fun = RF_MEAN;
                else if (!strcmp(f, "median")) e->reorder_fun = RF_MEDIAN;
                else if (!strcmp(f, "sum")) e->reorder_fun = RF_SUM;
                else if (!strcmp(f, "length")) e->reorder_fun = RF_LENGTH;
                else if (!strcmp(f, "max")) e->reorder_fun = RF_MAX;
                else if (!strcmp(f, "min")) e->reorder_fun = RF_MIN;
                else { free(key);
                    return fail(p, "reorder(): FUN=%s is not implemented; use mean, median, "
                                "sum, length, max or min", f); }
                free(f);
            } else if (!strcmp(key, ".desc") || !strcmp(key, "decreasing")) {
                int d = 0;
                if (parse_bool(p, &d)) { free(key); return fail(p, "%s= expects TRUE or FALSE", id[0] == 'f' ? ".desc" : "decreasing"); }
                if (d) e->reorder_desc = !e->reorder_desc;
            } else {
                char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "%s() option `%s` is not implemented; "
                         "supported: %s", id, key, fct ? ".fun=, .desc=" : "FUN=, decreasing=");
                free(key);
                return fail(p, "%s", msg);
            }
            free(key);
            skip_ws(p);
        }
        if (expect(p, ')')) return -1;
        e->is_factor = 1;
        free(id);
    } else if (!strcmp(id, "factor")) {
        if (expect(p, '(')) return -1;
        e->col = colname(p);
        if (!e->col) return *p->err ? -1 : fail(p, "expected a column name in factor() near \"%.20s\"", p->s);
        skip_ws(p);
        if (*p->s == ',') {                       /* factor(col, levels=c(...)) */
            p->s++;
            char *key = ident(p);
            if (!key || strcmp(key, "levels") || expect(p, '='))
                return fail(p, "factor() supports only levels=c(...)", "");
            free(key);
            if (parse_levels(p, &e->levels, &e->nlevels)) return -1;
        }
        if (expect(p, ')')) return -1;
        e->is_factor = 1;
        free(id);
    } else {
        e->col = id;
        e->is_factor = 0;
    }
    /* The source text becomes the default axis/legend title. A levels=c(...)
     * list is long enough to squeeze the panel to nothing, so elide it — the
     * title reads factor(col), and labs() still overrides it. */
    if (e->nlevels) {
        size_t n = strlen(e->col) + 10;
        e->expr = cp_xmalloc(n);
        snprintf(e->expr, n, "factor(%s)", e->col);
    } else e->expr = strndup(start, p->s - start);
    return 0;
}

static int parse_aes(P *p, PlotSpec *spec) {
    /* Several ggplot2 keys share one slot here (xmin= is x, ymax= is yend,
     * fill= is colour). A second mapping onto an occupied slot used to win
     * silently -- aes(x=hp, xmin=wt) plotted wt -- so remember which key
     * claimed each slot and refuse the collision, naming both. */
    const char *claimed[14] = {0};
    skip_ws(p);
    if (*p->s == ')') { p->s++; return 0; }
    for (;;) {
        skip_ws(p);
        /* named arg? lookahead for IDENT '=' (but not '==') */
        const char *save = p->s;
        char *key = ident(p);
        AesEntry *e = NULL;
        int slot = -1;
        skip_ws(p);
        if (key && *p->s == '=') {
            p->s++;
            if (!strcmp(key, "x") || !strcmp(key, "xmin")) { e = &spec->x; slot = 0; }
            else if (!strcmp(key, "y")) { e = &spec->y; slot = 1; }
            else if (!strcmp(key, "xend") || !strcmp(key, "xmax")) { e = &spec->xend; slot = 2; }
            else if (!strcmp(key, "yend") || !strcmp(key, "ymax")) { e = &spec->yend; slot = 3; }
            else if (!strcmp(key, "ymin")) { e = &spec->ymin; slot = 4; }
            else if (!strcmp(key, "chrom") || !strcmp(key, "chr")) { e = &spec->chrom; slot = 5; }
            else if (!strcmp(key, "label")) { e = &spec->label; slot = 6; }
            else if (!strcmp(key, "size")) { e = &spec->size; slot = 7; }
            else if (!strcmp(key, "shape")) { e = &spec->shape; slot = 8; }
            else if (!strcmp(key, "colour") || !strcmp(key, "color")
                  || !strcmp(key, "fill")) {
                e = &spec->colour; slot = 9;
                spec->colour.is_fill = key[0] == 'f';
            }
            else if (!strcmp(key, "group")) { e = &spec->group; slot = 10; }
            else if (!strcmp(key, "linetype")) { e = &spec->linetype; slot = 11; }
            else if (!strcmp(key, "alpha")) { e = &spec->alpha; slot = 13; }
            else if (!strcmp(key, "weight") || !strcmp(key, "linewidth"))
                return fail(p, "aes(%s=...) is not implemented as a mapping; a "
                            "discrete colour= groups lines and sets the legend, "
                            "group= groups without a legend, and "
                            "linewidth= is a per-layer constant (geom_line(linewidth=0.3))", key);
            else return fail(p, "aes(%s=...) is not implemented; supported: x, y, xend, yend, ymin, ymax, label, size, shape, linetype, group, chrom, colour, fill, alpha", key);
        } else {
            /* positional: the first unclaimed of x, y -- R's matching, so
             * aes(x=factor(g), v) puts v on y */
            p->s = save;
            free(key); key = NULL;
            if (!claimed[0]) { e = &spec->x; slot = 0; }
            else if (!claimed[1]) { e = &spec->y; slot = 1; }
            else return fail(p, "too many positional aes() arguments near \"%.20s\"", p->s);
        }
        const char *k2 = key ? key : (slot == 0 ? "x" : "y");
        /* fill= beside colour= (either order): two aesthetics, as ggplot2
         * has them -- the fill goes to the second slot, which only a filled
         * point glyph (geom_point(shape=21..25)) reads; validated later */
        int split = 0;
        if (slot == 9 && claimed[9] && !claimed[12]
            && (claimed[9][0] == 'f') != (k2[0] == 'f')) {
            if (k2[0] == 'f') { e = &spec->pfill; slot = 12; }
            else {                               /* fill came first: move it */
                spec->pfill = spec->colour;
                memset(&spec->colour, 0, sizeof spec->colour);
                claimed[12] = claimed[9];
            }
            spec->pfill.is_fill = 1;
            spec->colour.is_fill = 0;            /* colour= is the outline */
            split = 1;
        }
        if (claimed[slot] && !split) {
            char msg[CP_ERRLEN];
            if (!strcmp(claimed[slot], k2))
                snprintf(msg, sizeof msg, "aes(%s=) is given twice", k2);
            else if (slot == 9)
                snprintf(msg, sizeof msg, "aes(): %s= and %s= both map the colour "
                         "aesthetic (fill and colour are one aesthetic here; on "
                         "geom_boxplot the key chooses body vs chrome); give one",
                         claimed[slot], k2);
            else
                snprintf(msg, sizeof msg, "aes(): %s= and %s= both map the %s slot "
                         "(they are aliases here); give one", claimed[slot], k2,
                         slot == 0 ? "x" : slot == 2 ? "xend/xmax" : "yend/ymax");
            return fail(p, "%s", msg);
        }
        claimed[slot] = k2;                  /* key is kept alive by this */
        if (aes_value(p, e)) return -1;
        if (e->reorder_by && slot != 0 && slot != 1)
            return fail(p, "aes(%s=reorder(...)) is not implemented; reorder() "
                        "orders the x or y axis only (give a legend order with "
                        "factor(col, levels=c(...)))", k2);
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        return expect(p, ')');
    }
}

static int parse_labs(P *p, PlotSpec *spec) {
    skip_ws(p);
    if (*p->s == ')') { p->s++; return 0; }
    for (;;) {
        char *key = ident(p);
        if (!key || expect(p, '=')) return fail(p, "labs() takes key=\"value\" pairs", "");
        /* ggplot2 uses labs(x=NULL) to drop a title entirely, as distinct from
         * x="" which keeps the reserved space. Accept the spelling; we render
         * it as empty, which differs from ggplot2 only in that the blank line
         * is still reserved. */
        skip_ws(p);
        char *val;
        if (!strncmp(p->s, "NULL", 4) && !isalnum((unsigned char)p->s[4]) && p->s[4] != '_') {
            p->s += 4;
            val = cp_xstrdup("");
        } else if (!(val = string_lit(p)))
            return fail(p, "labs(%s=...) expects a quoted string or NULL", key);
        if (!strcmp(key, "title")) spec->lab_title = val;
        else if (!strcmp(key, "subtitle")) spec->lab_subtitle = val;
        else if (!strcmp(key, "caption")) spec->lab_caption = val;
        else if (!strcmp(key, "x")) spec->lab_x = val;
        else if (!strcmp(key, "y")) spec->lab_y = val;
        else if (!strcmp(key, "colour") || !strcmp(key, "color")) spec->lab_colour = val;
        else if (!strcmp(key, "fill")) spec->lab_fill = val;
        else if (!strcmp(key, "shape")) spec->lab_shape = val;
        else if (!strcmp(key, "size")) spec->lab_size = val;
        else if (!strcmp(key, "linetype")) spec->lab_linetype = val;
        else if (!strcmp(key, "alpha")) spec->lab_alpha = val;
        else return fail(p, "labs(%s=...) is not implemented; supported: title, subtitle, caption, x, y, colour, fill, shape, size, linetype, alpha", key);
        free(key);
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        return expect(p, ')');
    }
}

/* raw value token: filename or bare word (until , ) or whitespace) */
static char *raw_token(P *p) {
    if (is_quote(p)) return string_lit(p);
    const char *s = p->s;
    while (*p->s && !strchr(",() \t\n", *p->s)) p->s++;
    if (p->s == s) return NULL;
    return strndup(s, p->s - s);
}

/* placement: kind name already consumed; parse ([anchor][, k=v...]) */
static int parse_place(P *p, const char *kind, HPlace *pl) {
    pl->kind = !strcmp(kind, "top_of") ? PL_TOP_OF
             : !strcmp(kind, "beneath") ? PL_BENEATH
             : !strcmp(kind, "right_of") ? PL_RIGHT_OF : PL_LEFT_OF;
    pl->anchor = NULL; pl->pad = 0.01; pl->width = -1; pl->height = -1;
    pl->given = 1;
    if (expect(p, '(')) return -1;
    skip_ws(p);
    if (*p->s == ')') { p->s++; return 0; }
    for (;;) {
        skip_ws(p);
        const char *save = p->s;
        char *key = ident(p);
        skip_ws(p);
        if (key && *p->s == '=') {
            p->s++;
            skip_ws(p);
            const char *nsave = p->s;
            double v = strtod(p->s, (char **)&p->s);
            if (p->s == nsave || !isfinite(v) || v < 0 || (strcmp(key, "pad") && v <= 0))
                return fail(p, strcmp(key, "pad") ? "placement option `%s` must be a positive number"
                                                  : "placement option `%s` must be a non-negative number", key);
            if (!strcmp(key, "pad")) pl->pad = v;
            else if (!strcmp(key, "width")) pl->width = v;
            else if (!strcmp(key, "height")) pl->height = v;
            else return fail(p, "placement option `%s` not implemented; supported: pad, width, height", key);
        } else {
            p->s = save;
            pl->anchor = raw_token(p);
            if (!pl->anchor) return fail(p, "bad placement anchor near \"%.20s\"", p->s);
        }
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        return expect(p, ')');
    }
}

/* ---- track (locus-browser) mode ---- */
static TrackObj *trk_new(P *p, PlotSpec *spec, TrackType t) {
    if (spec->ntracks == MAX_TRACKS) {
        char msg[CP_ERRLEN];
        snprintf(msg, sizeof msg, "too many tracks: the figure holds at most %d", MAX_TRACKS);
        fail(p, "%s", msg);
        return NULL;
    }
    TrackObj *o = &spec->tobjs[spec->ntracks++];
    memset(o, 0, sizeof *o);
    o->gap_pt = -1;                     /* signal(gap=): unset, so 0 can mean none */
    o->type = t;
    return o;
}

/* Per-track-type option sets, mirroring what render_tracks.c reads: the
 * generic parser accepted coverage(cluster=samples) and dropped it. */
static const char *trk_name(TrackType t) {
    static const char *nm[] = { "coverage", "interval", "genes", "arcs", "matrix", "cytoband",
                                "signal" };
    return nm[t];
}
static int trk_opt_ok(TrackType t, const char *key) {
    if (!strcmp(key, "name") || !strcmp(key, "height") || !strcmp(key, "data")) return 1;
    if (!strcmp(key, "max")) return t == TRK_COVERAGE;
    if (!strcmp(key, "color") || !strcmp(key, "colour"))
        return t == TRK_COVERAGE || t == TRK_INTERVAL || t == TRK_GENES || t == TRK_ARCS
            || t == TRK_SIGNAL;
    if (!strcmp(key, "rowgroup") || !strcmp(key, "rowcolour") || !strcmp(key, "rowcolor")
        || !strcmp(key, "rowbar") || !strcmp(key, "rowmeta"))
        return t == TRK_MATRIX || t == TRK_SIGNAL;
    if (!strcmp(key, "cluster") || !strcmp(key, "rownames") || !strcmp(key, "colnames")
        || !strcmp(key, "x") || !strcmp(key, "background")
        || !strcmp(key, "discrete"))
        return t == TRK_MATRIX;
    if (!strcmp(key, "raster")) return t == TRK_MATRIX || t == TRK_SIGNAL;
    if (!strcmp(key, "bar")) return t == TRK_MATRIX || t == TRK_SIGNAL;
    if (!strcmp(key, "style")) return t == TRK_SIGNAL;
    if (!strcmp(key, "transcripts")) return t == TRK_GENES;
    if (!strcmp(key, "labels")) return t == TRK_INTERVAL;
    if (!strcmp(key, "smooth") || !strcmp(key, "points") || !strcmp(key, "ylim")
        || !strcmp(key, "linewidth") || !strcmp(key, "size") || !strcmp(key, "gap"))
        return t == TRK_SIGNAL;
    return 0;
}
static const char *trk_opt_menu(TrackType t) {
    switch (t) {
    case TRK_COVERAGE: return "name=, height=, data=, color=, max=";
    case TRK_INTERVAL: return "name=, height=, data=, color=, labels=";
    case TRK_ARCS: return "name=, height=, data=, color=";
    case TRK_GENES: return "name=, height=, data=, color=, transcripts=";
    case TRK_MATRIX: return "name=, height=, data=, cluster=, rownames=, colnames=, "
                            "x=, bar=, background=, rowgroup=, rowmeta=, rowcolour=, rowbar=, discrete=, raster=";
    case TRK_SIGNAL: return "name=, height=, data=, rowgroup=, rowmeta=, rowcolour=, rowbar=, style=, bar=, smooth=, "
                            "points=, colour=c(...), ylim=c(lo, hi), linewidth=, gap=";
    default: return "name=, height=, data=";
    }
}

static int parse_trk_args(P *p, TrackObj *o) {
    skip_ws(p);
    if (*p->s == ')') { p->s++; goto done; }
    for (;;) {
        skip_ws(p);
        const char *save = p->s;
        char *key = ident(p);
        skip_ws(p);
        if (key && *p->s == '=') {
            p->s++;
            if (!trk_opt_ok(o->type, key)) {
                char msg[CP_ERRLEN];
                int known = !strcmp(key, "max") || !strcmp(key, "color") || !strcmp(key, "colour")
                         || !strcmp(key, "cluster") || !strcmp(key, "rownames")
                         || !strcmp(key, "colnames") || !strcmp(key, "transcripts")
                         || !strcmp(key, "labels") || !strcmp(key, "rowgroup")
                         || !strcmp(key, "rowcolour") || !strcmp(key, "rowcolor")
                         || !strcmp(key, "rowbar") || !strcmp(key, "rowmeta")
                         || !strcmp(key, "smooth") || !strcmp(key, "points")
                         || !strcmp(key, "ylim") || !strcmp(key, "linewidth")
                         || !strcmp(key, "size") || !strcmp(key, "discrete");
                snprintf(msg, sizeof msg, "option `%s` is %s %s(); supported: %s", key,
                         known ? "not valid for" : "not implemented on",
                         trk_name(o->type), trk_opt_menu(o->type));
                return fail(p, "%s", msg);
            }
            if (!strcmp(key, "name")) {
                o->name = string_lit(p);
                if (!o->name) return fail(p, "name= expects a quoted string", "");
            } else if (!strcmp(key, "height")) {
                skip_ws(p); { const char *sv = p->s; o->height = strtod(p->s, (char **)&p->s);
                if (p->s == sv || !isfinite(o->height) || o->height <= 0)
                    return fail(p, "height= must be a positive number (inches)", ""); }
            } else if (!strcmp(key, "max")) {
                skip_ws(p); { const char *sv = p->s; o->max_value = strtod(p->s, (char **)&p->s);
                if (p->s == sv || !isfinite(o->max_value) || o->max_value <= 0)
                    return fail(p, "max= must be a positive number", ""); }
            } else if (!strcmp(key, "color") || !strcmp(key, "colour")) {
                skip_ws(p);
                if (o->type == TRK_SIGNAL && p->s[0] == 'c' && p->s[1] == '(') {
                    /* colour=c("series"="#..", ...): one colour per series,
                     * the list scale_colour_manual(values=) takes. A single
                     * quoted colour below paints every series alike. */
                    p->s += 2;
                    o->ser_col = cp_xmalloc(MAX_MANUAL_COLS * sizeof(Col));
                    o->ser_name = cp_xmalloc(MAX_MANUAL_COLS * sizeof(char *));
                    if (parse_colour_values(p, o->ser_col, o->ser_name, MAX_MANUAL_COLS,
                                            &o->nser_col, "colour=c(...)"))
                        return -1;
                    if (o->nser_col < 1)
                        return fail(p, "signal(colour=c()) names no colours; give one per "
                                    "series, e.g. colour=c(\"Ground Truth\"=\"black\")", "");
                } else {
                    char *v = string_lit(p);
                    if (!v || parse_color(v, &o->color))
                        return fail(p, o->type == TRK_SIGNAL
                                    ? "signal(colour=) expects a quoted colour for every "
                                      "series, or c(\"series\"=\"colour\", ...) for each"
                                    : "bad track colour", "");
                    o->has_color = 1;
                }
            } else if (!strcmp(key, "gap")) {
                skip_ws(p);
                const char *save = p->s;
                double gp = strtod(p->s, (char **)&p->s);
                if (p->s == save || !(gp >= 0) || !isfinite(gp))
                    return fail(p, "gap= expects the blank space between strips in "
                                "points, >= 0 (default 2)", "");
                o->gap_pt = gp;
            } else if (!strcmp(key, "style")) {
                char *v = word(p);
                if (!v) return fail(p, "style= expects \"line\" or \"bars\"", "");
                if (!strcmp(v, "bars") || !strcmp(v, "bar")) o->bars = 1;
                else if (!strcmp(v, "line") || !strcmp(v, "lines")) o->bars = 0;
                else return fail(p, "style=\"%s\" invalid; use \"line\" or \"bars\"", v);
            } else if (!strcmp(key, "smooth")) {
                /* the loess span, as geom_smooth(span=); 0 draws the raw
                 * polyline through the points in position order */
                skip_ws(p);
                const char *save = p->s;
                double v = strtod(p->s, (char **)&p->s);
                if (p->s == save || !(v >= 0 && v <= 1))
                    return fail(p, "smooth= expects a loess span in (0, 1], or 0 for the "
                                "raw line through the points", "");
                o->smooth = v;
            } else if (!strcmp(key, "points")) {
                char *v = word(p);
                if (!v) return fail(p, "points= expects on or off", "");
                if (!strcmp(v, "on") || !strcmp(v, "show") || !strcmp(v, "TRUE")
                    || !strcmp(v, "true")) o->points = 1;
                else if (!strcmp(v, "off") || !strcmp(v, "none") || !strcmp(v, "hide")
                         || !strcmp(v, "FALSE") || !strcmp(v, "false")) o->points = 0;
                else return fail(p, "points=%s invalid; use on or off", v);
            } else if (!strcmp(key, "ylim")) {
                if (parse_lim_pair(p, "ylim=", &o->ylim_lo, &o->ylim_hi)) return -1;
                o->has_ylim = 1;
            } else if (!strcmp(key, "linewidth") || !strcmp(key, "size")) {
                /* the line geoms' linewidth=, in ggplot units (size= is the
                 * pre-3.4 spelling); the default 0.5 is geom_line's */
                skip_ws(p);
                const char *save = p->s;
                double v = strtod(p->s, (char **)&p->s);
                if (p->s == save || !(v > 0) || !isfinite(v))
                    return fail(p, "%s= expects a number > 0, in ggplot linewidth units "
                                "(0.5 = geom_line's default)", key);
                o->line_lw = v;
            } else if (!strcmp(key, "data")) {
                o->data = string_lit(p);
                if (!o->data) return fail(p, "data= expects a quoted path", "");
            } else if (!strcmp(key, "cluster")) {
                char *v = word(p);
                if (!v) return fail(p, "cluster= expects samples or none", "");
                if (!strcmp(v, "samples") || !strcmp(v, "rows")) o->cluster = 1;
                else if (!strcmp(v, "none") || !strcmp(v, "off")) o->cluster = 0;
                else return fail(p, "cluster=%s invalid; use samples or none", v);
            } else if (!strcmp(key, "rownames")) {
                /* left/right read as on: the matrix track draws its sample
                 * labels on one side only, and heatmap() spells sides */
                char *v = word(p);
                if (!v) return fail(p, "rownames= expects on or off", "");
                if (!strcmp(v, "off") || !strcmp(v, "none") || !strcmp(v, "hide")
                    || !strcmp(v, "FALSE") || !strcmp(v, "false")) o->hide_rownames = 1;
                else if (!strcmp(v, "on") || !strcmp(v, "show") || !strcmp(v, "left")
                         || !strcmp(v, "right") || !strcmp(v, "TRUE") || !strcmp(v, "true"))
                    o->hide_rownames = 0;
                else return fail(p, "rownames=%s invalid; use on or off", v);
            } else if (!strcmp(key, "colnames")) {
                /* Symmetric with rownames=. For a CpG matrix the per-probe
                 * labels are almost always noise -- 127 of them collapse into
                 * an unreadable band about a third of the figure high -- so
                 * turning them off has to be reachable. */
                char *v = word(p);
                if (!v) return fail(p, "colnames= expects on or off", "");
                if (!strcmp(v, "off") || !strcmp(v, "none") || !strcmp(v, "hide")
                    || !strcmp(v, "FALSE") || !strcmp(v, "false")) o->hide_colnames = 1;
                else if (!strcmp(v, "on") || !strcmp(v, "show") || !strcmp(v, "top")
                         || !strcmp(v, "bottom") || !strcmp(v, "TRUE") || !strcmp(v, "true"))
                    o->hide_colnames = 0;
                else return fail(p, "colnames=%s invalid; use on or off", v);
            } else if (!strcmp(key, "x")) {
                /* x=genomic puts each cell at its own coordinate; x=index is
                 * the probe-index grid, and stays the default because it is
                 * what makes every column readable when there are few. */
                char *v = word(p);
                if (!v) return fail(p, "x= expects genomic or index", "");
                if (!strcmp(v, "genomic") || !strcmp(v, "coord") || !strcmp(v, "bp"))
                    o->genomic_x = 1;
                else if (!strcmp(v, "index") || !strcmp(v, "column") || !strcmp(v, "even"))
                    o->genomic_x = 0;
                else return fail(p, "x=%s invalid; use genomic or index", v);
            } else if (!strcmp(key, "bar")) {
                skip_ws(p);
                const char *save = p->s;
                double w = strtod(p->s, (char **)&p->s);
                if (p->s == save || !(w > 0) || !isfinite(w))
                    return fail(p, "bar= expects a width in bp > 0", "");
                o->bar_bp = w;
            } else if (!strcmp(key, "rowgroup")) {
                o->rowgroup = string_lit(p);
                if (!o->rowgroup || !*o->rowgroup)
                    return fail(p, "rowgroup= expects the quoted separator that "
                                "splits a sample name, e.g. rowgroup=\" | \"", "");
            } else if (!strcmp(key, "rowmeta")) {
                o->rowmeta = string_lit(p);
                if (!o->rowmeta || !*o->rowmeta)
                    return fail(p, "rowmeta= expects the quoted path of a sample "
                                "metadata sheet (first column the sample key, one "
                                "annotation per further column), e.g. "
                                "rowmeta=\"samples.tsv\"", "");
            } else if (!strcmp(key, "rowcolour") || !strcmp(key, "rowcolor")) {
                o->rowcolour = string_lit(p);
                if (!o->rowcolour || !*o->rowcolour)
                    return fail(p, "rowcolour= expects the quoted path of a colour "
                                "table (`group colour`, or `column value colour` with "
                                "rowmeta=), e.g. rowcolour=\"colours.tsv\"", "");
            } else if (!strcmp(key, "rowbar")) {
                /* Two forms: the on/off flag (single band following rowgroup=),
                 * and a comma-separated, ordered list of rowmeta= column names,
                 * each drawn as its own adjacent band. */
                char *v = word(p);
                if (!v || !*v) return fail(p, "rowbar= expects on/off, or a quoted "
                                           "list of rowmeta= column names, e.g. "
                                           "rowbar=\"cell_type,source\"", "");
                if (!strcmp(v, "on") || !strcmp(v, "TRUE") || !strcmp(v, "true")
                    || !strcmp(v, "T") || !strcmp(v, "1")) o->rowbar = 1;
                else if (!strcmp(v, "off") || !strcmp(v, "FALSE") || !strcmp(v, "false")
                         || !strcmp(v, "F") || !strcmp(v, "0")) o->rowbar = 0;
                else {
                    /* a column list: split on commas, trimming surrounding blanks */
                    o->rowbar_cols = cp_xmalloc(MAX_MANUAL_COLS * sizeof(char *));
                    o->n_rowbar_cols = 0;
                    char *s = v;
                    while (*s) {
                        while (*s == ' ' || *s == '\t') s++;
                        char *start = s;
                        while (*s && *s != ',') s++;
                        char *endp = s;
                        while (endp > start && (endp[-1] == ' ' || endp[-1] == '\t')) endp--;
                        if (endp == start)
                            return fail(p, "rowbar=\"...\" has an empty column name; "
                                        "list them as rowbar=\"cell_type,source\"", "");
                        if (o->n_rowbar_cols == MAX_MANUAL_COLS)
                            return fail(p, "rowbar=\"...\": too many band columns "
                                        "(at most a handful)", "");
                        char *col = cp_xmalloc((size_t)(endp - start) + 1);
                        memcpy(col, start, (size_t)(endp - start));
                        col[endp - start] = 0;
                        o->rowbar_cols[o->n_rowbar_cols++] = col;
                        if (*s == ',') { s++; if (!*s) return fail(p, "rowbar=\"...\" ends with a comma", ""); }
                    }
                    if (o->n_rowbar_cols == 0)
                        return fail(p, "rowbar=\"...\" listed no columns", "");
                }
            } else if (!strcmp(key, "labels")) {
                /* The same spellings rownames= takes, so a reader who knows one
                 * knows the other. */
                char *v = word(p);
                if (!v) return fail(p, "labels= expects on or off", "");
                if (!strcmp(v, "off") || !strcmp(v, "none") || !strcmp(v, "hide")
                    || !strcmp(v, "FALSE") || !strcmp(v, "false")) o->labels = -1;
                else if (!strcmp(v, "on") || !strcmp(v, "show") || !strcmp(v, "all")
                         || !strcmp(v, "TRUE") || !strcmp(v, "true")) o->labels = 1;
                else if (!strcmp(v, "auto")) o->labels = 0;
                else return fail(p, "labels=%s invalid; use on or off", v);
            } else if (!strcmp(key, "background")) {
                char *v = string_lit(p);
                if (!v || parse_color(v, &o->bg_color))
                    return fail(p, "background= expects a colour (names or #RRGGBB)", "");
                o->has_bg = 1;
            } else if (!strcmp(key, "discrete")) {
                /* heatmap(discrete=TRUE)'s twin: a 0/1 call matrix is
                 * indistinguishable from measurements without being told. */
                char *v = word(p);
                if (!v) return fail(p, "discrete= expects TRUE or FALSE", "");
                if (!strcmp(v, "TRUE") || !strcmp(v, "true") || !strcmp(v, "T")
                    || !strcmp(v, "on") || !strcmp(v, "1")) o->discrete = 1;
                else if (!strcmp(v, "FALSE") || !strcmp(v, "false") || !strcmp(v, "F")
                         || !strcmp(v, "off") || !strcmp(v, "0")) o->discrete = 0;
                else return fail(p, "discrete=%s invalid; use TRUE or FALSE", v);
            } else if (!strcmp(key, "raster")) {
                char *v = word(p);
                if (!v) return fail(p, "raster= expects TRUE or FALSE", "");
                if (!strcmp(v, "TRUE") || !strcmp(v, "true") || !strcmp(v, "T")
                    || !strcmp(v, "on") || !strcmp(v, "1")) o->raster = 1;
                else if (!strcmp(v, "FALSE") || !strcmp(v, "false") || !strcmp(v, "F")
                         || !strcmp(v, "off") || !strcmp(v, "0")) o->raster = 2;
                else return fail(p, "raster=%s invalid; use TRUE or FALSE", v);
            } else if (!strcmp(key, "transcripts")) {
                char *v = word(p);
                if (!v) return fail(p, "transcripts= expects all or canonical", "");
                if (!strcmp(v, "all")) o->all_transcripts = 1;
                else if (!strcmp(v, "canonical") || !strcmp(v, "longest")) o->all_transcripts = 0;
                else return fail(p, "transcripts=%s invalid; use all or canonical", v);
            } else {
                char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "track option `%s` not implemented; supported "
                         "on %s(): %s", key, trk_name(o->type), trk_opt_menu(o->type));
                return fail(p, "%s", msg);
            }
        } else {
            p->s = save;
            char *v = raw_token(p);
            if (!v || o->data) return fail(p, "unexpected argument near \"%.20s\"", save);
            o->data = v;
        }
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        if (expect(p, ')')) return -1;
        break;
    }
done:
    if (!o->data) return fail(p, "this track needs a data file", "");
    if (o->rowgroup && o->rowmeta)
        return fail(p, "rowgroup=\"SEP\" splits an annotation out of the sample name, "
                    "rowmeta=\"file\" reads annotations from a sheet -- give one or "
                    "the other, not both", "");
    if (o->n_rowbar_cols > 0 && !o->rowmeta)
        return fail(p, "rowbar=\"col,col2\" names metadata columns to draw as bands, "
                    "so it needs rowmeta=\"samples.tsv\"; use rowbar=on for the single "
                    "band that follows rowgroup=", "");
    if (o->rowmeta && o->n_rowbar_cols == 0)
        return fail(p, "rowmeta=\"samples.tsv\" is drawn through rowbar=; say which "
                    "columns become bands, e.g. rowbar=\"cell_type,source\"", "");
    if (o->rowbar && !o->rowgroup)
        return fail(p, "rowbar=on draws the band that follows rowgroup=, so it needs "
                    "rowgroup=\"SEP\"; for metadata bands use rowmeta= with "
                    "rowbar=\"col,col2\"", "");
    if (o->rowbar && !o->rowcolour)
        return fail(p, "rowbar=on draws each group's colour as a band spanning its "
                    "rows, so it needs rowcolour=\"group colour\" (and rowgroup=\"SEP\") "
                    "to know the colours", "");
    if (o->rowcolour && !o->rowgroup && !o->rowmeta)
        return fail(p, "rowcolour= colours the annotations, so it needs rowgroup=\"SEP\" "
                    "(a `group colour` table) or, for metadata bands, "
                    "rowmeta=\"samples.tsv\" (a `column value colour` table); without "
                    "one there is nothing to colour", "");
    if (o->type == TRK_SIGNAL && o->bars && (o->smooth > 0 || o->points))
        return fail(p, "signal(style=\"bars\") draws each value as a bar; smooth= and "
                    "points= belong to style=\"line\"", "");
    if (o->type == TRK_SIGNAL && o->bar_bp > 0 && !o->bars)
        return fail(p, "signal(bar=) is the bar width of style=\"bars\"; add "
                    "style=\"bars\" or drop bar=", "");
    if (o->type == TRK_SIGNAL && o->has_color && o->nser_col > 0)
        return fail(p, "signal(): colour=\"one colour\" and colour=c(...) contradict; "
                    "give one or the other", "");
    return 0;
}

static HMObj *hm_new(P *p, PlotSpec *spec, HMType t) {
    if (spec->nhobjs == MAX_HMOBJS) { fail(p, "too many heatmap objects", ""); return NULL; }
    HMObj *o = &spec->hobjs[spec->nhobjs++];
    memset(o, 0, sizeof *o);
    o->type = t;
    o->place.kind = spec->nhobjs == 1 ? PL_FULL : PL_TOP_OF;
    o->place.pad = 0.01; o->place.width = -1; o->place.height = -1;
    o->name = cp_xmalloc(8);
    sprintf(o->name, "h%d", spec->nhobjs);
    return o;
}

static int is_place_name(const char *s) {
    return !strcmp(s, "top_of") || !strcmp(s, "beneath")
        || !strcmp(s, "right_of") || !strcmp(s, "left_of");
}

/* Which options each placed object honours (heatmap.c reads them by type;
 * the rest parsed and vanished, so legend(cluster=both) was accepted). */
static const char *hm_obj_name(HMType t) {
    return t == HM_HEATMAP ? "heatmap" : t == HM_ANNOTATION ? "annotation"
         : t == HM_LEGEND ? "legend" : "dendrogram";
}
static int hm_opt_ok(HMType t, const char *key) {
    if (!strcmp(key, "name")) return 1;
    if (!strcmp(key, "title")) return t != HM_DENDROGRAM;
    if (!strcmp(key, "data")) return t == HM_HEATMAP || t == HM_ANNOTATION;
    if (!strcmp(key, "columns")) return t == HM_ANNOTATION;
    if (!strcmp(key, "column") || !strcmp(key, "values") || !strcmp(key, "palette")
        || !strcmp(key, "limits") || !strcmp(key, "label.angle")
        || !strcmp(key, "label_angle") || !strcmp(key, "label.colour")
        || !strcmp(key, "label.size") || !strcmp(key, "label_size")
        || !strcmp(key, "label.min.size") || !strcmp(key, "label_min_size")
        || !strcmp(key, "label.color") || !strcmp(key, "label_colour")
        || !strcmp(key, "title.side") || !strcmp(key, "title_side")
        || !strcmp(key, "title.angle") || !strcmp(key, "title_angle")
        || !strcmp(key, "axis") || !strcmp(key, "side")
        || !strcmp(key, "show.legend") || !strcmp(key, "show_legend"))
        return t == HM_ANNOTATION;
    if (!strcmp(key, "cluster") || !strcmp(key, "rownames") || !strcmp(key, "colnames")
        || !strcmp(key, "aspect") || !strcmp(key, "discrete")
        || !strcmp(key, "colsplit") || !strcmp(key, "rowsplit")
        || !strcmp(key, "gap") || !strcmp(key, "label.format")
        || !strcmp(key, "label_format")) return t == HM_HEATMAP;
    if (!strcmp(key, "labels") || !strcmp(key, "box") || !strcmp(key, "grid"))
        return t == HM_HEATMAP || t == HM_ANNOTATION;
    if (!strcmp(key, "missing") || !strcmp(key, "ncol") || !strcmp(key, "nrow"))
        return t == HM_LEGEND;
    return 0;
}
static const char *hm_opt_menu(HMType t) {
    switch (t) {
    case HM_HEATMAP: return "name=, data=, title=, cluster=, rownames=, colnames=, "
                            "labels=, discrete=, aspect=, box=, grid=, colsplit=, "
                            "rowsplit=, gap=, placements";
    case HM_ANNOTATION: return "name=, data=, title=, title.side=, title.angle=, column=, values=, "
                               "palette=, limits=, labels=, label.angle=, label.colour=, label.size=, label.min.size=, box=, grid=, "
                               "placements; under a grammar plot axis=, side=, show.legend=";
    case HM_LEGEND: return "name=, title=, missing=, ncol=, nrow=, placements (e.g. right_of(\"m\"))";
    default: return "name=, placements (e.g. left_of(\"m\"))";
    }
}

static int parse_colour_values(P *p, Col *cols, char **names, int cap, int *n,
                               const char *what);

/* heatmap(...) / annotation(file, ...) / legend(...) argument list */
static int parse_hm_args(P *p, HMObj *o, int want_data) {
    skip_ws(p);
    if (*p->s == ')') { p->s++; goto done; }
    for (;;) {
        skip_ws(p);
        const char *save = p->s;
        char *key = ident(p);
        skip_ws(p);
        if (key && *p->s == '(' && is_place_name(key)) {
            if (parse_place(p, key, &o->place)) return -1;
        } else if (key && *p->s == '=') {
            p->s++;
            if (!strcmp(key, "width") || !strcmp(key, "height") || !strcmp(key, "pad"))
                /* the size belongs to the placement, and its unit is not
                 * inches -- both were guesses the bare-option error left
                 * the reader to make */
                return fail(p, "%s= goes inside the placement, e.g. top_of(\"m\", "
                            "height=0.03); width=/height=/pad= are fractions of the "
                            "first heatmap's width/height, not inches", key);
            if (!hm_opt_ok(o->type, key)) {
                char msg[CP_ERRLEN];
                const char *where = hm_opt_ok(HM_HEATMAP, key) && hm_opt_ok(HM_ANNOTATION, key)
                                  ? "heatmap() and annotation()"
                                  : hm_opt_ok(HM_HEATMAP, key) ? "heatmap()"
                                  : hm_opt_ok(HM_ANNOTATION, key) ? "annotation()"
                                  : hm_opt_ok(HM_LEGEND, key) ? "legend()"
                                  : NULL;
                if (where)
                    snprintf(msg, sizeof msg, "option `%s` is not valid for %s(); %s= applies "
                             "to %s. %s() takes: %s", key, hm_obj_name(o->type), key, where,
                             hm_obj_name(o->type), hm_opt_menu(o->type));
                else
                    snprintf(msg, sizeof msg, "option `%s` not implemented; supported for %s(): %s",
                             key, hm_obj_name(o->type), hm_opt_menu(o->type));
                return fail(p, "%s", msg);
            }
            if (!strcmp(key, "name")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "name= expects a quoted string", "");
                o->name = v; o->name_given = 1;
            } else if (!strcmp(key, "ncol") || !strcmp(key, "nrow")) {
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || v < 1 || v != (int)v)
                    return fail(p, "%s= expects a positive integer", key);
                p->s = end;
                if (key[1] == 'c') o->leg_ncol = (int)v; else o->leg_nrow = (int)v;
                if (o->leg_ncol && o->leg_nrow)
                    return fail(p, "legend(): give ncol= or nrow=, not both", "");
            } else if (!strcmp(key, "missing")) {
                /* the label of the background/NA swatch on a track key;
                 * missing=none drops the swatch (the same off-spellings the
                 * other options take) */
                skip_ws(p);
                if (is_quote(p)) {
                    o->missing = string_lit(p);
                    if (!o->missing || !*o->missing)
                        return fail(p, "missing= expects a quoted label, or none", "");
                } else {
                    char *v = word(p);
                    if (v && (!strcmp(v, "none") || !strcmp(v, "off") || !strcmp(v, "FALSE")
                              || !strcmp(v, "false"))) o->missing_off = 1;
                    else return fail(p, "missing= expects a quoted label (missing=\"Missing\") "
                                     "or none", "");
                }
            } else if (!strcmp(key, "data")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "data= expects a quoted path", "");
                o->data = v;
            } else if (!strcmp(key, "column")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "column= expects a quoted column name", "");
                o->column = v;
            } else if (!strcmp(key, "columns")) {
                /* a side matrix: c("EnhA1", ...) or "all" (every column after
                 * the key), one band each -- wheatmap's WHeatmap(anno,
                 * RightOf()), ComplexHeatmap's multi-column annotation */
                skip_ws(p);
                if (p->s[0] == 'c' && p->s[1] == '(') {
                    if (parse_levels(p, &o->columns, &o->ncolumns)) return -1;
                    if (o->ncolumns == 0) return fail(p, "columns=c() is empty%s", "");
                } else {
                    char *v = string_lit(p);
                    if (!v || strcmp(v, "all"))
                        return fail(p, "columns= expects c(\"a\", \"b\", ...) or \"all\"%s", "");
                    o->columns_all = 1;
                }
            } else if (!strcmp(key, "label.angle") || !strcmp(key, "label_angle")) {
                /* run labels stood on end, ComplexHeatmap's column_title_rot:
                 * forty narrow runs fit side by side only at 90 degrees */
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || (v != 0 && v != 90))
                    return fail(p, "label.angle= takes 0 or 90", "");
                p->s = end;
                o->label_angle = v;
            } else if (!strcmp(key, "label.size") || !strcmp(key, "label_size")
                       || !strcmp(key, "label.min.size") || !strcmp(key, "label_min_size")) {
                /* run label text in pt: label.size= fixes it (the labels
                 * spread on their leaders rather than shrink to fit the
                 * runs); label.min.size= floors the shrink, then spreads */
                int mn = strstr(key, "min") != NULL;
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0) || v > 72)
                    return fail(p, mn ? "label.min.size= takes a size in pt (0 < size <= 72)"
                                      : "label.size= takes a size in pt (0 < size <= 72)", "");
                p->s = end;
                if (mn) o->label_min_size = v; else o->label_size = v;
            } else if (!strcmp(key, "label.colour") || !strcmp(key, "label.color")
                       || !strcmp(key, "label_colour")) {
                char *v = string_lit(p);
                if (!v || parse_color(v, &o->label_col))
                    return fail(p, "label.colour= expects a quoted colour", "");
                o->has_label_col = 1;
            } else if (!strcmp(key, "limits")) {
                /* a numeric band's ramp domain, as scale_fill_*(limits=) is
                 * the heatmap's: the midpoint of a blue-white-red ramp lands
                 * where the reader expects, and two bands can share a ramp */
                if (parse_lim_pair(p, "annotation(limits=)", &o->lim_lo, &o->lim_hi))
                    return -1;
                o->has_limits = 1;
            } else if (!strcmp(key, "colsplit") || !strcmp(key, "rowsplit")) {
                char *v = string_lit(p);
                if (!v || !*v)
                    return fail(p, "%s= names an annotation on this heatmap, e.g. "
                                "colsplit=\"group\"", key);
                if (key[0] == 'c') o->colsplit = v; else o->rowsplit = v;
            } else if (!strcmp(key, "gap")) {
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0) || !isfinite(v))
                    return fail(p, "gap= expects a positive width in points", "");
                p->s = end;
                o->gap = v;
            } else if (!strcmp(key, "axis")) {
                /* grammar mode: key the band on the x categories (under the
                 * panel, the default) or the y categories (beside it) */
                char *v = word(p);
                if (v && !strcmp(v, "y")) o->gr_axis_y = 1;
                else if (v && !strcmp(v, "x")) o->gr_axis_y = 0;
                else return fail(p, "annotation(axis=) takes \"x\" or \"y\"%s", "");
                o->gr_axis_given = 1;
            } else if (!strcmp(key, "show.legend") || !strcmp(key, "show_legend")) {
                int on = 1;
                if (parse_bool(p, &on)) return fail(p, "show.legend= expects TRUE or FALSE%s", "");
                o->gr_no_legend = !on;
            } else if (!strcmp(key, "side")) {
                char *v = word(p);
                if (v && !strcmp(v, "left")) o->gr_side = 1;
                else if (v && !strcmp(v, "right")) o->gr_side = 2;
                else if (v && !strcmp(v, "bottom")) o->gr_side = 3;
                else return fail(p, "annotation(side=) takes left or right (axis=\"y\"), "
                                 "or bottom (axis=\"x\")%s", "");
            } else if (!strcmp(key, "title.side") || !strcmp(key, "title_side")) {
                char *v = word(p);
                if (v && !strcmp(v, "left")) o->title_side = SIDE_LEFT;
                else if (v && !strcmp(v, "right")) o->title_side = SIDE_RIGHT;
                else if (v && !strcmp(v, "top")) o->title_side = SIDE_NONE;
                else if (v && !strcmp(v, "bottom")) o->title_side = SIDE_BOTTOM;
                else return fail(p, "title.side= takes left, right, top or bottom", "");
                o->title_side_set = 1;
            } else if (!strcmp(key, "title.angle") || !strcmp(key, "title_angle")) {
                /* ComplexHeatmap's annotation_name_rot: 90 stands a thin
                 * vertical band's title on end so a run of them stays apart */
                skip_ws(p);
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || (v != 0 && v != 90))
                    return fail(p, "title.angle= takes 0 or 90%s", "");
                p->s = end;
                o->title_angle = v;
            } else if (!strcmp(key, "values")) {
                /* this band's own colours, spelled as scale_fill_manual's */
                skip_ws(p);
                if (is_quote(p)) {
                    /* values="colours.tsv": a (level, colour) table, for a
                     * band with more levels than a c(...) list holds */
                    o->values_file = string_lit(p);
                    if (!o->values_file || !*o->values_file)
                        return fail(p, "values= expects c(...) or a quoted "
                                    "(level, colour) file path", "");
                    goto next_opt;
                }
                if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
                else return fail(p, "values= expects c(\"level\"=\"#..\", ...), "
                                 "c(\"#..\", ...) or \"colours.tsv\"", "");
                o->values = cp_xmalloc(MAX_MANUAL_COLS * sizeof(Col));
                o->value_names = cp_xmalloc(MAX_MANUAL_COLS * sizeof(char *));
                if (parse_colour_values(p, o->values, o->value_names, MAX_MANUAL_COLS,
                                        &o->nvalues, "annotation(values=c(...))"))
                    return -1;
                if (o->nvalues == 0)
                    return fail(p, "annotation(values=c()) is empty", "");
            } else if (!strcmp(key, "palette")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "palette= expects a quoted name, e.g. "
                                    "palette=\"Set2\" or palette=\"bwr\"", "");
                /* which kind fits -- a qualitative set for a categorical
                 * band, a ramp for a numeric one -- is known once the file
                 * is read; here only the name is checked */
                if (!annotation_palette_name_ok(v))
                    return fail(p, "unknown palette `%s`: a ColorBrewer name (Set2, "
                                "Dark2, RdBu, Blues, ...) or a ramp (viridis, bwr, "
                                "parula, magma, ...)", v);
                o->palette = v;
            } else if (!strcmp(key, "title")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "title= expects a quoted string", "");
                o->title = v;
            } else if (!strcmp(key, "cluster")) {
                char *v = word(p);           /* both and "both" alike */
                if (!v) return fail(p, "cluster= expects rows, cols, both, "
                                    "diagonal, symmetric, or none", "");
                if (!strcmp(v, "rows")) o->cluster = CL_ROWS;
                else if (!strcmp(v, "cols") || !strcmp(v, "columns")) o->cluster = CL_COLS;
                else if (!strcmp(v, "both")) o->cluster = CL_BOTH;
                else if (!strcmp(v, "diagonal")) o->cluster = CL_DIAGONAL;
                else if (!strcmp(v, "symmetric")) o->cluster = CL_SYMMETRIC;
                /* `off` because rownames=/colnames= spell it that way. */
                else if (!strcmp(v, "none") || !strcmp(v, "off")) o->cluster = CL_NONE;
                else return fail(p, "cluster=%s invalid; use rows, cols, both, "
                                 "diagonal, symmetric, or none", v);
            } else if (!strcmp(key, "rownames") || !strcmp(key, "colnames")) {
                int row = key[0] == 'r';
                char *v = word(p);
                if (!v) return fail(p, "%s= expects left/right (rownames) or top/bottom (colnames), or none", key);
                Side s;
                /* `off`/`hide`/`on` because matrix() tracks spell the same idea
                 * that way; the two modes should not disagree on how to say
                 * it. `on` takes the side the default layout puts labels on. */
                if (!strcmp(v, "none") || !strcmp(v, "off") || !strcmp(v, "hide")
                    || !strcmp(v, "FALSE") || !strcmp(v, "false"))
                    s = SIDE_NONE;
                else if (!strcmp(v, "on") || !strcmp(v, "show") || !strcmp(v, "TRUE")
                         || !strcmp(v, "true"))
                    s = row ? SIDE_RIGHT : SIDE_BOTTOM;
                else if (row && !strcmp(v, "left")) s = SIDE_LEFT;
                else if (row && !strcmp(v, "right")) s = SIDE_RIGHT;
                else if (!row && !strcmp(v, "top")) s = SIDE_TOP;
                else if (!row && !strcmp(v, "bottom")) s = SIDE_BOTTOM;
                else return fail(p, row ? "rownames= must be left, right, on, or none"
                                        : "colnames= must be top, bottom, on, or none", "");
                if (row) o->rownames = s; else o->colnames = s;
            } else if (!strcmp(key, "labels")) {
                char *v = word(p);
                if (!v) return fail(p, "labels= expects data/on or none/off", "");
                if (!strcmp(v, "data") || !strcmp(v, "on") || !strcmp(v, "true")
                    || !strcmp(v, "TRUE") || !strcmp(v, "T") || !strcmp(v, "1")) o->label_data = 1;
                else if (!strcmp(v, "none") || !strcmp(v, "off") || !strcmp(v, "false")
                         || !strcmp(v, "FALSE") || !strcmp(v, "F") || !strcmp(v, "0")) o->label_data = 0;
                else return fail(p, "labels=%s invalid; use data/on or none/off", v);
            } else if (!strcmp(key, "label.format") || !strcmp(key, "label_format")) {
                /* ComplexHeatmap's sprintf() in cell_fun: "%.2f" keeps 0.10 from
                 * printing as 0.1 beside 0.25. Exactly one conversion of a
                 * double (f, e, g), flags/width/precision only, so the string
                 * is safe to hand to snprintf; %% is a literal percent. */
                char *v = string_lit(p);
                if (!v) return fail(p, "label.format= expects a quoted format, e.g. \"%%.2f\"", "");
                int nconv = 0, bad = 0;
                for (const char *q = v; *q && !bad; q++) {
                    if (*q != '%') continue;
                    if (q[1] == '%') { q++; continue; }
                    q++;
                    while (*q && strchr("-+ #0", *q)) q++;
                    while (*q >= '0' && *q <= '9') q++;
                    if (*q == '.') { q++; while (*q >= '0' && *q <= '9') q++; }
                    if (!*q || !strchr("fFeEgG", *q)) bad = 1; else nconv++;
                }
                if (bad || nconv != 1 || strlen(v) > 32)
                    return fail(p, "label.format=\"%s\" needs exactly one number "
                                "conversion such as %%.2f, %%.1e or %%.3g", v);
                o->label_fmt = v;
            } else if (!strcmp(key, "discrete")) {
                /* The fill kind. Text cells already say "categorical" on their
                 * own, so this exists for the matrix of numeric CODES -- a 0/1/2
                 * call matrix -- which is indistinguishable from measurements
                 * without being told. discrete=FALSE is the way back: it pins
                 * the continuous reading, so text cells stay the error they
                 * have always been rather than quietly changing meaning. */
                char *v = word(p);
                if (!v) return fail(p, "discrete= expects TRUE or FALSE", "");
                if (!strcmp(v, "TRUE") || !strcmp(v, "true") || !strcmp(v, "T")
                    || !strcmp(v, "on") || !strcmp(v, "1")) o->discrete = 1;
                else if (!strcmp(v, "FALSE") || !strcmp(v, "false") || !strcmp(v, "F")
                         || !strcmp(v, "off") || !strcmp(v, "0")) o->discrete = -1;
                else return fail(p, "discrete=%s invalid; use TRUE or FALSE", v);
            } else if (!strcmp(key, "aspect")) {
                skip_ws(p);
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || v <= 0)
                    return fail(p, "aspect= expects a positive number "
                                "(1 = square)", "");
                p->s = end;
                o->aspect = v;
            } else if (!strcmp(key, "box")) {
                /* A quoted value is a colour and implies on, so the common case
                 * -- box="grey40" -- does not need box=on beside it. */
                skip_ws(p);
                if (*p->s == '"') {
                    char *v = string_lit(p);
                    if (!v || parse_color(v, &o->box_col))
                        return fail(p, "box= expects on/off or a quoted colour", "");
                    o->box = 1;
                } else {
                    char *v = ident(p);
                    if (!v) return fail(p, "box= expects on/off or a quoted colour", "");
                    if (!strcmp(v, "on") || !strcmp(v, "true") || !strcmp(v, "TRUE")
                        || !strcmp(v, "T") || !strcmp(v, "1")) {
                        o->box = 1;
                        Col grey = {0.4, 0.4, 0.4, 0};   /* as matrix() tracks frame theirs */
                        o->box_col = grey;
                    }
                    else if (!strcmp(v, "none") || !strcmp(v, "off")
                             || !strcmp(v, "false") || !strcmp(v, "FALSE")
                             || !strcmp(v, "F") || !strcmp(v, "0")) o->box = 0;
                    else return fail(p, "box=%s invalid; use on/off or a quoted colour", v);
                }
            } else if (!strcmp(key, "grid")) {
                /* Separators BETWEEN the cells, where box= frames the block.
                 * Same spelling rules as box=: a quoted value is a colour and
                 * implies on. geom_tile(colour="grey70") is the ggplot2 idea. */
                skip_ws(p);
                if (*p->s == '"') {
                    char *v = string_lit(p);
                    if (!v || parse_color(v, &o->grid_col))
                        return fail(p, "grid= expects on/off or a quoted colour", "");
                    o->grid = 1;
                } else {
                    char *v = ident(p);
                    if (!v) return fail(p, "grid= expects on/off or a quoted colour", "");
                    if (!strcmp(v, "on") || !strcmp(v, "true") || !strcmp(v, "TRUE")
                        || !strcmp(v, "T") || !strcmp(v, "1")) {
                        o->grid = 1;
                        Col grey = {0.702, 0.702, 0.702, 0};   /* grey70: dim on white, legible on fills */
                        o->grid_col = grey;
                    }
                    else if (!strcmp(v, "none") || !strcmp(v, "off")
                             || !strcmp(v, "false") || !strcmp(v, "FALSE")
                             || !strcmp(v, "F") || !strcmp(v, "0")) o->grid = 0;
                    else return fail(p, "grid=%s invalid; use on/off or a quoted colour", v);
                }
            } else {
                char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "option `%s` not implemented; supported for %s(): %s",
                         key, hm_obj_name(o->type), hm_opt_menu(o->type));
                return fail(p, "%s", msg);
            }
        } else {
            p->s = save;
            char *v = raw_token(p);
            if (v && *v && !want_data && o->type == HM_HEATMAP)
                /* the heatmap's table is the leading data term (or stdin);
                 * a bare path here was reported as a mystery argument */
                return fail(p, "heatmap() takes no positional file; put it first "
                            "(`%s + heatmap()`) or give data=\"...\"", v);
            if (!v || !want_data || o->data)
                return fail(p, "unexpected argument near \"%.20s\"", save);
            o->data = v;
        }
    next_opt:
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        if (expect(p, ')')) return -1;
        break;
    }
done:
    if ((o->label_angle || o->has_label_col || o->label_size > 0 || o->label_min_size > 0)
        && !o->label_data)
        return fail(p, "label.angle=/label.colour=/label.size=/label.min.size= style the run "
                    "labels; add labels=data", "");
    if (o->label_fmt && !o->label_data)
        return fail(p, "label.format= formats the cell labels; add labels=on", "");
    if (o->label_size > 0 && o->label_min_size > 0)
        return fail(p, "label.size= fixes the run label size and label.min.size= floors "
                    "its shrink; give one", "");
    if (o->gap > 0 && !o->colsplit && !o->rowsplit)
        return fail(p, "gap= sizes the colsplit=/rowsplit= separators; give one", "");
    if (o->title_side && !o->title)
        return fail(p, "title.side= places title=; give the title too", "");
    if ((o->values || o->values_file) && o->palette)
        return fail(p, "annotation() takes values= or palette=, not both", "");
    if (want_data && !o->data && o->type == HM_ANNOTATION)
        return fail(p, "annotation() needs a data file: annotation(groups.csv, top_of(\"name\"))", "");
    return 0;
}

/* parse a gradient/viridis/jet/bwr scale body into `fs`; `k` is the suffix
 * after scale_(fill|colour)_ , `fn` the prefix for error messages */
/* scale_*(breaks=c(0, 5), labels=c("0", ">=5")) on a continuous fill or
 * colour: the colourbar's ticks and their text (ggplot2's arguments). One
 * label per break; labels= alone has no ticks to name, so it needs breaks=. */
static int parse_fill_breaks_labels(P *p, const char *key, FillScale *fs) {
    if (!(p->s[0] == 'c' && p->s[1] == '(')) {
        /* a single value: breaks=5, labels=">=5" */
        if (!strcmp(key, "breaks")) {
            char *end; double v = strtod(p->s, &end);
            if (end == p->s || !isfinite(v)) return fail(p, "breaks= expects c(numbers)%s", "");
            p->s = end; fs->brk[0] = v; fs->nbrk = 1; return 0;
        }
        char *v = string_lit(p);
        if (!v) return fail(p, "labels= expects c(\"text\", ...)%s", "");
        fs->blab[0] = v; fs->nblab = 1; return 0;
    }
    p->s += 2;
    int *n = key[0] == 'b' ? &fs->nbrk : &fs->nblab;
    *n = 0;
    for (;;) {
        skip_ws(p);
        if (*p->s == ')') { p->s++; break; }
        if (*n >= 16) return fail(p, "%s= holds at most 16 values", key);
        if (key[0] == 'b') {
            char *end; double v = strtod(p->s, &end);
            if (end == p->s || !isfinite(v)) return fail(p, "breaks= expects c(numbers)%s", "");
            p->s = end; fs->brk[(*n)++] = v;
        } else {
            char *v = string_lit(p);
            if (!v) return fail(p, "labels= expects c(\"text\", ...)%s", "");
            fs->blab[(*n)++] = v;
        }
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        if (*p->s == ')') { p->s++; break; }
        return fail(p, "expected , or ) in %s=c(...)", key);
    }
    return 0;
}

static int check_fill_breaks_labels(P *p, const FillScale *fs) {
    if (fs->nblab && !fs->nbrk)
        return fail(p, "labels= names the colourbar ticks; give breaks=c(...) with it%s", "");
    if (fs->nblab && fs->nblab != fs->nbrk) {
        char msg[CP_ERRLEN];
        snprintf(msg, sizeof msg, "breaks= and labels= differ in length (%d vs %d)",
                 fs->nbrk, fs->nblab);
        return fail(p, "%s", msg);
    }
    return 0;
}

static int parse_grad_scale(P *p, FillScale *fs, const char *k, const char *fn) {
    if (!strcmp(k, "viridis")) fs->kind = FILL_VIRIDIS;
    else if (!strcmp(k, "jet")) fs->kind = FILL_JET;
    else if (!strcmp(k, "parula")) fs->kind = FILL_PARULA;
    else if (!strcmp(k, "bwr")) fs->kind = FILL_BWR;
    else if (!strcmp(k, "turbo")) fs->kind = FILL_TURBO;
    else if (!strcmp(k, "coolwarm")) fs->kind = FILL_COOLWARM;
    else if (!strcmp(k, "magma")) fs->kind = FILL_MAGMA;
    else if (!strcmp(k, "inferno")) fs->kind = FILL_INFERNO;
    else if (!strcmp(k, "plasma")) fs->kind = FILL_PLASMA;
    else if (!strcmp(k, "cividis")) fs->kind = FILL_CIVIDIS;
    else if (!strcmp(k, "rocket")) fs->kind = FILL_ROCKET;
    else if (!strcmp(k, "mako")) fs->kind = FILL_MAKO;
    else if (!strcmp(k, "gradient")) {
        fs->kind = FILL_GRADIENT;
        parse_color("#132B43", &fs->low); parse_color("#56B1F7", &fs->high);
    } else if (!strcmp(k, "gradientn")) {
        fs->kind = FILL_GRADIENTN;            /* colours= is required, below */
    } else if (!strcmp(k, "gradient2")) {
        fs->kind = FILL_GRADIENT2;
        parse_color("#832424", &fs->low); parse_color("white", &fs->mid);
        parse_color("#3A3A98", &fs->high); fs->midpoint = 0;
    } else {
        char msg[256];   /* the supported list is long now */
        snprintf(msg, sizeof msg, "`%s%s()` not implemented; supported: "
                 "viridis, magma, inferno, plasma, cividis, rocket, mako, "
                 "parula, turbo, coolwarm, bwr, jet, gradient, gradient2, gradientn", fn, k);
        return fail(p, "%s", msg);
    }
    int is_grad = fs->kind == FILL_GRADIENT || fs->kind == FILL_GRADIENT2;
    skip_ws(p);
    while (*p->s != ')') {
        char *key = ident(p);
        if (!key || expect(p, '=')) return fail(p, "bad scale argument", "");
        skip_ws(p);
        /* low=/mid=/high=/midpoint= are gradient() stops; a fixed palette
         * (viridis, jet, ...) ignored them and painted its own ramp */
        if (!is_grad && (!strcmp(key, "low") || !strcmp(key, "mid")
                         || !strcmp(key, "high") || !strcmp(key, "midpoint"))) {
            char msg[CP_ERRLEN];
            snprintf(msg, sizeof msg, "%s= is not valid for %s%s(): the palette is "
                     "fixed; use %sgradient(low=, high=) or %sgradient2(low=, mid=, "
                     "high=, midpoint=)", key, fn, k, fn, fn);
            return fail(p, "%s", msg);
        }
        if (fs->kind == FILL_GRADIENTN && (!strcmp(key, "colours") || !strcmp(key, "colors"))) {
            if (!(p->s[0] == 'c' && p->s[1] == '('))
                return fail(p, "colours= expects c(\"#rrggbb\", ...)%s", "");
            p->s += 2;
            fs->ngn = 0;
            for (;;) {
                skip_ws(p);
                if (*p->s == ')') { p->s++; break; }
                char *v = string_lit(p);
                if (!v) return fail(p, "colours=c(...) expects quoted colours%s", "");
                if (fs->ngn >= GRADN_MAX) return fail(p, "colours=c(...) holds at most 64 colours%s", "");
                if (parse_color(v, &fs->gn[fs->ngn])) return fail(p, "bad colour \"%s\" in colours=", v);
                fs->ngn++;
                skip_ws(p);
                if (*p->s == ',') { p->s++; continue; }
                if (*p->s == ')') { p->s++; break; }
                return fail(p, "expected , or ) in colours=c(...)%s", "");
            }
        } else if (fs->kind == FILL_GRADIENTN && !strcmp(key, "values")) {
            if (!(p->s[0] == 'c' && p->s[1] == '('))
                return fail(p, "values= expects c(0, ..., 1)%s", "");
            p->s += 2;
            int nv = 0;
            for (;;) {
                skip_ws(p);
                if (*p->s == ')') { p->s++; break; }
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || !isfinite(v)) return fail(p, "values=c(...) expects numbers%s", "");
                p->s = end;
                if (nv >= GRADN_MAX) return fail(p, "values=c(...) holds at most 64 numbers%s", "");
                fs->gnv[nv++] = v;
                skip_ws(p);
                if (*p->s == ',') { p->s++; continue; }
                if (*p->s == ')') { p->s++; break; }
                return fail(p, "expected , or ) in values=c(...)%s", "");
            }
            fs->has_gnv = nv;
        } else if (!strcmp(key, "midpoint")) {
            if (fs->kind != FILL_GRADIENT2)
                return fail(p, "midpoint= belongs to %sgradient2()", fn);
            char *end;
            fs->midpoint = strtod(p->s, &end);
            if (end == p->s) return fail(p, "midpoint= expects a number", "");
            if (!isfinite(fs->midpoint)) return fail(p, "midpoint= must be finite", "");
            p->s = end;
        } else if (!strcmp(key, "limits")) {         /* c(lo, hi) — domain + squish */
            if (parse_lim_pair(p, "limits=", &fs->lim_lo, &fs->lim_hi)) return -1;
            fs->has_limits = 1;
        } else if (!strcmp(key, "breaks") || !strcmp(key, "labels")) {
            if (parse_fill_breaks_labels(p, key, fs)) return -1;
        } else if (!strcmp(key, "trans") || !strcmp(key, "transform")) {
            /* ggplot2's trans="log10": colour by log10(value), ticks at the
             * powers, labelled in data units; a value <= 0 takes na.value */
            char *v = string_lit(p);
            if (!v) return fail(p, "trans= expects a quoted name%s", "");
            if (!strcmp(v, "log10")) fs->log_base = 10;
            else if (!strcmp(v, "log2")) fs->log_base = 2;
            else if (!strcmp(v, "identity")) fs->log_base = 0;
            else { char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "trans=\"%s\" not implemented on a colour scale "
                         "(log10, log2, identity)", v);
                free(v); return fail(p, "%s", msg); }
            free(v);
        } else if (!strcmp(key, "na.value")) {
            /* ggplot2's na.value: what a missing cell is painted. "white"
             * turns NA spacer columns into true gaps. */
            char *v = string_lit(p);
            if (!v || parse_color(v, &fs->na))
                return fail(p, "na.value= expects a quoted colour", "");
            fs->has_na = 1;
        } else {
            char *v = string_lit(p); Col c;
            if (!v || parse_color(v, &c))
                return fail(p, "bad colour for `%s` (use names or #RRGGBB)", key);
            if (!strcmp(key, "low")) fs->low = c;
            else if (!strcmp(key, "mid")) {
                if (fs->kind != FILL_GRADIENT2)
                    return fail(p, "mid= belongs to %sgradient2()", fn);
                fs->mid = c;
            }
            else if (!strcmp(key, "high")) fs->high = c;
            else return fail(p, "scale option `%s` not implemented", key);
        }
        skip_ws(p);
        if (*p->s == ',') { p->s++; skip_ws(p); }
    }
    p->s++;
    if (fs->kind == FILL_GRADIENTN) {
        if (fs->ngn < 2)
            return fail(p, "%sgradientn() needs colours=c(...) with at least two colours", fn);
        if (fs->has_gnv) {
            if (fs->has_gnv != fs->ngn)
                return fail(p, "%sgradientn(values=) needs one position per colour", fn);
            for (int i = 0; i < fs->ngn; i++)
                if (fs->gnv[i] < 0 || fs->gnv[i] > 1 || (i && fs->gnv[i] < fs->gnv[i - 1]))
                    return fail(p, "%sgradientn(values=) must rise from 0 to 1", fn);
        }
    }
    return check_fill_breaks_labels(p, fs);
}

/* scale_(fill|colour)_manual(values=c(...)) — explicit discrete palette.
 * Elements are quoted colours, optionally named:  c("red","blue") or
 * c(setosa="red", virginica="#1b9e77"). Names map to factor levels; an
 * unnamed list maps by level order. */
/* scale_*_distiller(palette="YlOrBr"[, direction=-1][, limits=c(lo,hi)]):
 * a named ColorBrewer ramp as the continuous scale. direction follows
 * ggplot2: the DEFAULT -1 reverses the printed palette order so high values
 * take the light end; direction=1 reads the palette as printed (light low,
 * dark high) — usually what a light-to-dark manuscript figure wants. */
static int parse_distiller(P *p, FillScale *fs) {
    char *pname = NULL;
    int dir = -1;
    skip_ws(p);
    while (*p->s != ')') {
        char *key = ident(p);
        if (!key || expect(p, '=')) return fail(p, "bad scale_*_distiller argument", "");
        skip_ws(p);
        if (!strcmp(key, "palette")) {
            pname = string_lit(p);
            if (!pname) return fail(p, "palette= expects a quoted ColorBrewer name", "");
        } else if (!strcmp(key, "direction")) {
            char *end;
            double v = strtod(p->s, &end);
            if (end == p->s || (v != 1 && v != -1))
                return fail(p, "direction= expects 1 or -1", "");
            p->s = end; dir = (int)v;
        } else if (!strcmp(key, "limits")) {
            if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
            else return fail(p, "limits= expects c(lo, hi)", "");
            fs->lim_lo = strtod(p->s, (char **)&p->s);
            skip_ws(p); if (*p->s == ',') p->s++;
            fs->lim_hi = strtod(p->s, (char **)&p->s);
            if (!isfinite(fs->lim_lo) || !isfinite(fs->lim_hi)) return fail(p, "limits= must be finite numbers", "");
            skip_ws(p); if (*p->s == ')') p->s++;
            if (!(fs->lim_lo < fs->lim_hi))
                return fail(p, "limits= expects lo < hi", "");
            fs->has_limits = 1;
        } else if (!strcmp(key, "na.value")) {
            char *v = string_lit(p);
            if (!v || parse_color(v, &fs->na))
                return fail(p, "na.value= expects a quoted colour", "");
            fs->has_na = 1;
        } else if (!strcmp(key, "trans") || !strcmp(key, "transform")) {
            /* ggplot2's trans="log10": colour by log10(value), ticks at the
             * powers, labelled in data units; a value <= 0 takes na.value */
            char *v = string_lit(p);
            if (!v) return fail(p, "trans= expects a quoted name%s", "");
            if (!strcmp(v, "log10")) fs->log_base = 10;
            else if (!strcmp(v, "log2")) fs->log_base = 2;
            else if (!strcmp(v, "identity")) fs->log_base = 0;
            else { char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "trans=\"%s\" not implemented on a colour scale "
                         "(log10, log2, identity)", v);
                free(v); return fail(p, "%s", msg); }
            free(v);
        } else if (!strcmp(key, "breaks") || !strcmp(key, "labels")) {
            if (parse_fill_breaks_labels(p, key, fs)) return -1;
        } else return fail(p, "scale_*_distiller option `%s` not implemented "
                           "(palette=, direction=, limits=, breaks=, labels=, na.value=)", key);
        skip_ws(p);
        if (*p->s == ',') { p->s++; skip_ws(p); }
    }
    if (!pname) return fail(p, "scale_*_distiller needs palette=\"...\"", "");
    int nst, qual;
    if (brewer_lookup(pname, fs->stops, &nst, &qual))
        return fail(p, "unknown ColorBrewer palette `%s` (e.g. YlOrBr, YlGnBu, "
                    "Blues, Greys; RdBu, Spectral)", pname);
    if (qual)
        return fail(p, "`%s` is a qualitative set, not a ramp; use "
                    "scale_*_brewer(palette=) on a discrete aesthetic", pname);
    if (dir == -1)                       /* ggplot2's default orientation */
        for (int i = 0; i < nst / 2; i++) {
            Col t = fs->stops[i];
            fs->stops[i] = fs->stops[nst - 1 - i];
            fs->stops[nst - 1 - i] = t;
        }
    fs->nstops = nst;
    fs->kind = FILL_BREWER;
    if (check_fill_breaks_labels(p, fs)) return -1;
    return expect(p, ')');
}

/* scale_*_brewer(palette="Set2"): a qualitative ColorBrewer set for a
 * discrete colour/fill, routed through the manual-palette machinery so the
 * legend and level mapping come for free. Qualitative only: a sequential
 * palette's n-class sets are NOT its first n colours, so first-n would be a
 * silently different palette than R would draw. */
static int parse_brewer_discrete(P *p, PlotSpec *spec) {
    char *pname = NULL;
    skip_ws(p);
    while (*p->s != ')') {
        char *key = ident(p);
        if (!key || expect(p, '=')) return fail(p, "bad scale_*_brewer argument", "");
        skip_ws(p);
        if (!strcmp(key, "palette")) {
            pname = string_lit(p);
            if (!pname) return fail(p, "palette= expects a quoted ColorBrewer name", "");
        } else return fail(p, "scale_*_brewer option `%s` not implemented "
                           "(palette=)", key);
        skip_ws(p);
        if (*p->s == ',') { p->s++; skip_ws(p); }
    }
    if (!pname) return fail(p, "scale_*_brewer needs palette=\"...\"", "");
    Col stops[BREWER_MAX_STOPS]; int nst, qual;
    if (brewer_lookup(pname, stops, &nst, &qual))
        return fail(p, "unknown ColorBrewer palette `%s` (e.g. Set1, Set2, "
                    "Dark2, Paired)", pname);
    if (!qual)
        return fail(p, "`%s` is a continuous ramp; use "
                    "scale_*_distiller(palette=) instead", pname);
    for (int i = 0; i < nst; i++) {
        spec->manual_cols[i] = stops[i];
        spec->manual_names[i] = NULL;    /* positional, in factor level order */
    }
    spec->n_manual = nst;
    spec->has_manual = 1;
    spec->brewer_disc = pname;
    return expect(p, ')');
}

/* The body of a colour list, after its `c(`: "colour", ... positional, or
 * "name"="colour" / name="colour" keyed by level. Fills cols/names (a NULL
 * name = positional) up to cap and consumes the closing ')'. Shared by
 * scale_*_manual(values=) and signal(colour=), so the two spell colours the
 * same way; `what` names the caller in the messages. */
static int parse_colour_values(P *p, Col *cols, char **names, int cap, int *n,
                               const char *what) {
    *n = 0;
    for (;;) {
        skip_ws(p);
        if (*p->s == ')') { p->s++; break; }
        char *nm = NULL;
        const char *save = p->s;
        if (*p->s == '"') {                       /* "name" = "colour" ? */
            char *s = string_lit(p); skip_ws(p);
            if (*p->s == '=') { p->s++; nm = s; } else { free(s); p->s = save; }
        } else {                                   /* name = "colour" ? */
            char *id = ident(p); skip_ws(p);
            if (id && *p->s == '=') { p->s++; nm = id; } else { free(id); p->s = save; }
        }
        char *cv = string_lit(p); Col c;
        if (!cv || parse_color(cv, &c)) { free(nm); return fail(p, "bad colour in %s", what); }
        free(cv);
        if (*n >= cap) {
            free(nm);
            /* dropping the excess silently painted level 17 grey (or,
             * before the positional-shortfall check, in another level's
             * colour) with no warning -- the wrong-figure class. */
            char msg[CP_ERRLEN];
            snprintf(msg, sizeof msg, "%s holds at most %d colours", what, cap);
            return fail(p, "%s", msg);
        }
        cols[*n] = c;
        names[*n] = nm;
        (*n)++;
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        if (*p->s == ')') { p->s++; break; }
        return fail(p, "expected , or ) in %s", what);
    }
    return 0;
}

/* The body of labels=c(...) after its `c(`: the shape parse_colour_values
 * reads, with a quoted label where the colour would be. "name"="label" keys
 * a level as the data writes it; a bare "label" is positional. */
static int parse_label_values(P *p, char **labs, char **names, int cap, int *n) {
    *n = 0;
    for (;;) {
        skip_ws(p);
        if (*p->s == ')') { p->s++; break; }
        char *nm = NULL;
        const char *save = p->s;
        if (*p->s == '"') {
            char *s = string_lit(p); skip_ws(p);
            if (*p->s == '=') { p->s++; nm = s; } else { free(s); p->s = save; }
        } else {
            char *id = ident(p); skip_ws(p);
            if (id && *p->s == '=') { p->s++; nm = id; } else { free(id); p->s = save; }
        }
        skip_ws(p);
        char *lv = string_lit(p);
        if (!lv) { free(nm); return fail(p, "labels= expects quoted labels: "
                                         "labels=c(\"0\"=\"Unmethylated\", ...)", ""); }
        if (*n >= cap) {
            free(nm); free(lv);
            char msg[CP_ERRLEN];
            snprintf(msg, sizeof msg, "labels=c(...) holds at most %d labels", cap);
            return fail(p, "%s", msg);
        }
        labs[*n] = lv; names[*n] = nm;
        (*n)++;
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        if (*p->s == ')') { p->s++; break; }
        return fail(p, "expected , or ) in labels=c(...)", "");
    }
    return 0;
}

static int parse_manual_scale(P *p, PlotSpec *spec, const char *fn) {
    /* has_manual follows values=: labels= alone renames a key drawn in the
     * default palette, and must not read as an empty colour list */
    int seen = 0;
    skip_ws(p);
    while (*p->s != ')') {
        char *key = ident(p);
        if (!key || expect(p, '=')) return fail(p, "%s expects values=c(...)", fn);
        skip_ws(p);
        seen++;
        if (!strcmp(key, "values")) {
            spec->n_manual = 0; spec->has_manual = 1;
            spec->brewer_disc = NULL;    /* a later manual palette replaces a brewer one */
            if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
            else return fail(p, "values= expects c(\"#..\", ...)", "");
            if (parse_colour_values(p, spec->manual_cols, spec->manual_names, MAX_MANUAL_COLS,
                                    &spec->n_manual, "values=c(...)"))
                return -1;
        } else if (!strcmp(key, "labels")) {
            /* ggplot2's labels= on a manual scale: what the key prints per
             * level. Honoured by the discrete keys of heatmap and track mode;
             * the grammar-mode legend refuses it below rather than drop it. */
            if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
            else return fail(p, "labels= expects c(\"level\"=\"label\", ...)", "");
            if (parse_label_values(p, spec->manual_labs, spec->manual_lab_names,
                                   MAX_MANUAL_COLS, &spec->n_manual_labs))
                return -1;
        } else
            return fail(p, "scale_*_manual option `%s` not implemented (only values= and labels=)", key);
        skip_ws(p);
        if (*p->s == ',') { p->s++; skip_ws(p); }
    }
    p->s++;                                            /* consume ')' */
    if (!seen) return fail(p, "%s expects values=c(...) and/or labels=c(...)", fn);
    return 0;
}

/* xlim(lo, hi) / ylim(lo, hi) / limits=c(lo, hi): two numbers, lo < hi.
 * Used to read whatever strtod made of the text, so xlim(300, 50), xlim(5)
 * and xlim() all reached the renderer and died there with a message about
 * expand=. R's c(...) wrapper is accepted on xlim() too, since that is the
 * form ggplot2 users type; NA (the one-sided idiom) is refused by name. */
static int g_lim_any_order;   /* a reversed axis: limits=c(hi, lo), as ggplot2 writes it */
static int parse_lim_pair(P *p, const char *fn, double *lo, double *hi) {
    skip_ws(p);
    int wrapped = 0;
    if (p->s[0] == 'c' && p->s[1] == '(') { p->s += 2; wrapped = 1; }
    double v[2]; int na[2] = {0, 0}, n = 0;
    for (; n < 2; n++) {
        skip_ws(p);
        if (!strncmp(p->s, "NA_real_", 8)) { p->s += 8; na[n] = 1; v[n] = 0; }
        else if (!strncmp(p->s, "NA", 2) && !isalnum((unsigned char)p->s[2]) && p->s[2] != '_') {
            p->s += 2; na[n] = 1; v[n] = 0;
        } else {
            char *end;
            v[n] = strtod(p->s, &end);
            if (end == p->s) break;
            p->s = end;
        }
        skip_ws(p);
        if (*p->s == ',') { p->s++; continue; }
        n++; break;
    }
    if (n != 2) return fail(p, "%s expects two numbers, lo and hi", fn);
    if (wrapped && expect(p, ')')) return -1;
    if (na[0] || na[1])
        return fail(p, "%s one-sided limits (NA) are not implemented; give both ends", fn);
    if (g_lim_any_order && v[0] > v[1]) { double t = v[0]; v[0] = v[1]; v[1] = t; }
    if (!(v[0] < v[1])) {
        char got[96];
        snprintf(got, sizeof got, "%s: lo must be < hi (got %g, %g)", fn, v[0], v[1]);
        return fail(p, v[0] == v[1] ? "%s; equal ends leave no range"
                    : "%s; a reversed range is not implemented", got);
    }
    *lo = v[0]; *hi = v[1];
    return 0;
}

/* annotation(columns=c(...) | "all"): one band per column, chained edge to
 * edge. Bands go out from the anchor, so right_of/beneath chain in the
 * listed order and left_of/top_of in reverse: the block always reads in the
 * listed order left to right (or top to bottom). Each
 * band is titled by its column (on end under a vertical band, beside a
 * horizontal one); the block's name= goes to the band farthest out, so a
 * later right_of("name") sits after the whole block. */
static int expand_annotation_columns(P *p, PlotSpec *spec, int i0) {
    HMObj base = spec->hobjs[i0];
    char autonm[16]; snprintf(autonm, sizeof autonm, "h%d", i0 + 1);
    int named = base.name && strcmp(base.name, autonm);   /* name= was given */
    if (base.column)
        return fail(p, "annotation(): give column= or columns=, not both%s", "");
    if (base.title)
        return fail(p, "annotation(columns=) titles each band by its column; drop title=%s", "");
    if (base.place.kind == PL_FULL)
        return fail(p, "annotation(columns=) needs a placement (right_of(), beneath(), ...)%s", "");
    char **cols = base.columns; int nc = base.ncolumns;
    if (base.columns_all) {                   /* the header, after its key column */
        char err[CP_ERRLEN] = "";
        size_t L = strlen(base.data);
        char *buf = NULL;
        if (L > 3 && !strcmp(base.data + L - 3, ".gz")) buf = gz_read_all(base.data, err);
        else {
            FILE *f = fopen(base.data, "r");
            if (f) {
                buf = cp_xmalloc(65536);
                if (!fgets(buf, 65536, f)) buf[0] = 0;
                fclose(f);
            }
        }
        if (!buf) return fail(p, "annotation(columns=\"all\"): cannot read `%s`", base.data);
        char *nl = strpbrk(buf, "\r\n"); if (nl) *nl = 0;
        char sep = strchr(buf, '\t') ? '\t' : ',';
        cols = cp_xcalloc(MAX_HMOBJS + 2, sizeof(char *)); nc = 0;
        char *q = strchr(buf, sep);           /* skip the key column */
        while (q && nc <= MAX_HMOBJS) {
            char *b = q + 1; q = strchr(b, sep);
            size_t n = q ? (size_t)(q - b) : strlen(b);
            if (n >= 2 && b[0] == '"' && b[n - 1] == '"') { b++; n -= 2; }
            cols[nc] = cp_xmalloc(n + 1); memcpy(cols[nc], b, n); cols[nc][n] = 0;
            nc++;
        }
        if (nc == 0) return fail(p, "annotation(columns=\"all\"): `%s` has no column after its key", base.data);
    }
    if (spec->nhobjs - 1 + nc > MAX_HMOBJS)
        return fail(p, "annotation(columns=) would make too many heatmap objects (at most 32)%s", "");
    int rev = base.place.kind == PL_LEFT_OF || base.place.kind == PL_TOP_OF;
    int vert = base.place.kind == PL_LEFT_OF || base.place.kind == PL_RIGHT_OF;
    spec->nhobjs = i0;                        /* rebuild from the first slot */
    const char *prev = NULL;
    for (int k = 0; k < nc; k++) {
        HMObj *o = hm_new(p, spec, HM_ANNOTATION);
        if (!o) return -1;
        char *auto_name = o->name;
        *o = base;
        o->columns = NULL; o->ncolumns = 0; o->columns_all = 0;
        o->column = cols[rev ? nc - 1 - k : k];
        o->title = o->column;
        if (!base.title_side) o->title_side = vert ? SIDE_BOTTOM : SIDE_RIGHT;
        o->name = (k == nc - 1 && named) ? base.name : auto_name;
        if (k > 0) { o->place.anchor = cp_xstrdup(prev); o->place.pad = 0; }
        prev = o->name;
    }
    return 0;
}

static int parse_term(P *p, PlotSpec *spec) {
    char *name = ident(p);
    if (!name) return fail(p, "expected a function call near \"%.20s\"", p->s);
    if (expect(p, '(')) return -1;

    if (!strcmp(name, "aes")) return parse_aes(p, spec);
    if (!strcmp(name, "labs")) return parse_labs(p, spec);
    if (!strcmp(name, "xlab") || !strcmp(name, "ylab") || !strcmp(name, "ggtitle")) {
        char *val = string_lit(p);
        if (!val) return fail(p, "%s() expects a quoted string", name);
        if (name[0] == 'x') spec->lab_x = val;
        else if (name[0] == 'y') spec->lab_y = val;
        else spec->lab_title = val;
        skip_ws(p);
        if (*p->s == ',' && name[0] == 'g') {          /* ggtitle("T", subtitle="S") */
            p->s++;
            char *key = ident(p);
            if (!key || strcmp(key, "subtitle") || expect(p, '='))
                return fail(p, "ggtitle() takes (\"title\"[, subtitle=\"...\"])", "");
            free(key);
            if (!(spec->lab_subtitle = string_lit(p)))
                return fail(p, "ggtitle(subtitle=) expects a quoted string", "");
        }
        return expect(p, ')');
    }

    GeomType gt = GEOM_POINT;
    int is_geom = 1, is_repel = 0;
    if (!strcmp(name, "geom_point")) gt = GEOM_POINT;
    else if (!strcmp(name, "geom_jitter")) gt = GEOM_JITTER;
    else if (!strcmp(name, "geom_smooth")) gt = GEOM_SMOOTH;
    else if (!strcmp(name, "geom_line")) gt = GEOM_LINE;
    else if (!strcmp(name, "geom_col")) gt = GEOM_COL;
    else if (!strcmp(name, "geom_histogram")) gt = GEOM_HISTOGRAM;
    else if (!strcmp(name, "geom_boxplot")) gt = GEOM_BOXPLOT;
    else if (!strcmp(name, "geom_bar")) gt = GEOM_BAR;
    else if (!strcmp(name, "geom_tile")) gt = GEOM_TILE;
    /* geom_raster() is ggplot2's equal-sized-cell special case of geom_tile;
     * the distinction is a rendering optimisation there, so accept it as a
     * synonym rather than making the caller care. */
    else if (!strcmp(name, "geom_raster")) gt = GEOM_TILE;
    else if (!strcmp(name, "geom_hex")) gt = GEOM_TILE;   /* l->hex marks it */
    else if (!strcmp(name, "geom_segment")) gt = GEOM_SEGMENT;
    else if (!strcmp(name, "geom_errorbar") || !strcmp(name, "geom_errorbarh")) gt = GEOM_ERRORBAR;
    else if (!strcmp(name, "geom_linerange")) gt = GEOM_LINERANGE;
    else if (!strcmp(name, "geom_ribbon")) gt = GEOM_RIBBON;
    else if (!strcmp(name, "geom_density_ridges")) gt = GEOM_RIDGES;   /* ggridges */
    else if (!strcmp(name, "geom_rect")) gt = GEOM_RECT;
    else if (!strcmp(name, "geom_density")) gt = GEOM_DENSITY;
    else if (!strcmp(name, "geom_hline")) gt = GEOM_HLINE;
    else if (!strcmp(name, "geom_vline")) gt = GEOM_VLINE;
    else if (!strcmp(name, "geom_abline")) gt = GEOM_ABLINE;
    else if (!strcmp(name, "geom_text")) gt = GEOM_TEXT;
    else if (!strcmp(name, "geom_label")) gt = GEOM_LABEL;
    else if (!strcmp(name, "geom_text_repel")) { gt = GEOM_TEXT; is_repel = 1; }
    else if (!strcmp(name, "geom_label_repel")) { gt = GEOM_LABEL; is_repel = 1; }
    else is_geom = 0;
    if (is_geom) {
        if (spec->nlayers == MAX_LAYERS) return fail(p, "too many layers", "");
        Layer *l = &spec->layers[spec->nlayers++];
        l->type = gt; l->bins = 30; l->adjust = 1;   /* adjust default = 1 (density) */
        l->fill_seg = spec->nfsegs;                  /* new_scale_fill() calls so far */
        l->slope = 1;                                /* geom_abline default slope */
        l->repel = is_repel;
        l->eb_horiz = !strcmp(name, "geom_errorbarh");
        l->hex = !strcmp(name, "geom_hex");
        skip_ws(p);
        {
            /* generic layer args: color=/colour=/fill= sets a constant colour
             * for any geom (overriding the colour aesthetic, as ggplot does when
             * the aesthetic is set outside aes()); data=/y= give a second data
             * source and are only meaningful for segment/rect. */
            /* data= gives the layer its own file; y= names a different y
             * column. Both were segment/rect only -- the geoms built for a
             * second file -- but "raw points + a fitted line from another
             * table" is the ordinary ggplot figure, so point/jitter/line
             * take them too. */
            int se = (gt == GEOM_SEGMENT || gt == GEOM_RECT
                      || gt == GEOM_POINT || gt == GEOM_JITTER
                      || gt == GEOM_LINE || gt == GEOM_TEXT
                      || gt == GEOM_LABEL);
            while (*p->s != ')') {
                char *key = ident(p);
                skip_ws(p);
                if (key && !strcmp(key, "aes") && *p->s == '(') {
                    /* ggplot2's per-layer mapping. There is one aes() here,
                     * so say where the mapping goes instead of the generic
                     * argument menu, which reads as if aes() were a typo. */
                    if (gt == GEOM_ERRORBAR) {
                        /* the bar's own range: aes(ymin=, ymax=) vertical, or
                         * aes(xmin=, xmax=) horizontal (ggplot >= 3.5 infers
                         * the orientation the same way; geom_errorbarh is
                         * the older spelling). x and y stay top-level, so
                         * both directions can come from one point table. */
                        p->s++;
                        char *k[2] = {0}, *v[2] = {0};
                        int horiz = -1;
                        for (;;) {
                            skip_ws(p);
                            if (*p->s == ')') { p->s++; break; }
                            char *kk = ident(p);
                            if (!kk || expect(p, '=')) { free(kk);
                                return fail(p, "%s(aes(...)) takes xmin=/xmax= or ymin=/ymax=", name); }
                            char *vv = colname(p);
                            if (!vv) { free(kk);
                                return *p->err ? -1 : fail(p, "%s(aes()) expects a column name", name); }
                            int h = !strcmp(kk, "xmin") || !strcmp(kk, "xmax") ? 1
                                  : !strcmp(kk, "ymin") || !strcmp(kk, "ymax") ? 0 : -1;
                            if (h < 0) {
                                char msg[CP_ERRLEN];
                                snprintf(msg, sizeof msg, "%s(aes(%s=)) is not implemented; "
                                         "a layer aes() here takes only the bar range "
                                         "(xmin=/xmax= or ymin=/ymax=), x and y stay in the "
                                         "top-level aes()", name, kk);
                                free(kk); free(vv);
                                return fail(p, "%s", msg);
                            }
                            if (horiz >= 0 && h != horiz) { free(kk); free(vv);
                                return fail(p, "%s(aes()) mixes x and y ranges; give "
                                            "two layers, one per direction", name); }
                            horiz = h;
                            int hi = !strcmp(kk + 1, "max");
                            free(k[hi]); free(v[hi]);
                            k[hi] = kk; v[hi] = vv;
                            skip_ws(p);
                            if (*p->s == ',') p->s++;
                        }
                        if (!v[0] || !v[1]) {
                            free(k[0]); free(k[1]); free(v[0]); free(v[1]);
                            return fail(p, "%s(aes()) needs both ends: xmin= and xmax=, "
                                        "or ymin= and ymax=", name);
                        }
                        if (l->eb_horiz && !horiz) {
                            free(k[0]); free(k[1]); free(v[0]); free(v[1]);
                            return fail(p, "geom_errorbarh() draws xmin..xmax; for "
                                        "ymin/ymax use geom_errorbar()%s", "");
                        }
                        free(k[0]); free(k[1]);
                        free(l->eb_lo); free(l->eb_hi);
                        l->eb_lo = v[0]; l->eb_hi = v[1]; l->eb_horiz = horiz;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                        continue;
                    }
                    if (gt == GEOM_RECT) {
                        /* geom_rect(aes(xmin=, xmax=, ymin=, ymax=)): ggplot2's
                         * corner mapping, read from the layer's data= file.
                         * A value is a column or -Inf/Inf (the panel edge), so
                         * alternating row bands behind a discrete axis are
                         * aes(xmin=lo, xmax=hi, ymin=-Inf, ymax=Inf). */
                        p->s++;
                        static const char *rk[4] = { "xmin", "xmax", "ymin", "ymax" };
                        for (;;) {
                            skip_ws(p);
                            if (*p->s == ')') { p->s++; break; }
                            char *kk = ident(p);
                            skip_ws(p);
                            int ki = -1;
                            for (int q = 0; kk && q < 4; q++) if (!strcmp(kk, rk[q])) ki = q;
                            if (ki < 0 || *p->s != '=') {
                                char msg[CP_ERRLEN];
                                snprintf(msg, sizeof msg, "geom_rect(aes(%s)) is not "
                                         "implemented; a layer aes() here takes xmin=, "
                                         "xmax=, ymin=, ymax= (a column, or -Inf/Inf)",
                                         kk ? kk : "");
                                free(kk);
                                return fail(p, "%s", msg);
                            }
                            free(kk);
                            p->s++; skip_ws(p);
                            char *vv;
                            if (!strncmp(p->s, "-Inf", 4)) { vv = cp_xstrdup("-Inf"); p->s += 4; }
                            else if (!strncmp(p->s, "Inf", 3)) { vv = cp_xstrdup("Inf"); p->s += 3; }
                            else if (!(vv = colname(p)))
                                return *p->err ? -1 : fail(p, "geom_rect(aes(%s=)) expects "
                                                           "a column name or -Inf/Inf", rk[ki]);
                            free(l->rect_aes[ki]); l->rect_aes[ki] = vv;
                            skip_ws(p);
                            if (*p->s == ',') p->s++;
                        }
                        if (!l->rect_aes[0] != !l->rect_aes[1]
                            || !l->rect_aes[2] != !l->rect_aes[3])
                            return fail(p, "geom_rect(aes()) needs both ends of a side: "
                                        "xmin= with xmax=, ymin= with ymax=%s", "");
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                        continue;
                    }
                    if (gt == GEOM_TILE) {
                        /* geom_tile(aes(fill=col)): this layer's own fill, the
                         * ring of a dartboard whose scale new_scale_fill()
                         * separates from the others (ggnewscale) */
                        p->s++; skip_ws(p);
                        char *k2 = ident(p);
                        skip_ws(p);
                        if (!k2 || strcmp(k2, "fill") || *p->s != '=') { free(k2);
                            return fail(p, "geom_tile(aes(...)) takes fill= only: the "
                                        "layer's own fill, scaled apart with "
                                        "new_scale_fill(); x and y stay top-level%s", ""); }
                        free(k2);
                        p->s++; skip_ws(p);
                        int isf = !strncmp(p->s, "factor(", 7);
                        if (isf) p->s += 7;
                        char *v2 = colname(p);
                        if (!v2) return *p->err ? -1 : fail(p, "geom_tile(aes(fill=)) expects a column name%s", "");
                        skip_ws(p);
                        if (isf) { if (*p->s != ')') return fail(p, "factor( needs a )%s", ""); p->s++; skip_ws(p); }
                        if (*p->s != ')')
                            return fail(p, "geom_tile(aes()) takes one mapping, fill=%s", "");
                        p->s++;
                        free(l->fill_col); l->fill_col = v2; l->fill_factor = isf;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                        continue;
                    }
                    if (gt == GEOM_HLINE || gt == GEOM_VLINE) {
                        /* aes(yintercept=col): one line per row, ggplot2's
                         * per-facet reference line with data= */
                        const char *want = gt == GEOM_HLINE ? "yintercept" : "xintercept";
                        p->s++; skip_ws(p);
                        char *k2 = ident(p);
                        skip_ws(p);
                        if (!k2 || strcmp(k2, want) || *p->s != '=') { free(k2);
                            char msg[CP_ERRLEN];
                            snprintf(msg, sizeof msg, "%s(aes()) takes one mapping, %s=col",
                                     name, want);
                            return fail(p, "%s", msg); }
                        free(k2);
                        p->s++;
                        skip_ws(p);
                        if (isdigit((unsigned char)*p->s) || *p->s == '-' || *p->s == '.') {
                            char msg[CP_ERRLEN];
                            snprintf(msg, sizeof msg, "%s(aes(%s=<number>)) maps a constant; "
                                     "give the literal intercept, %s(%s=N), or name a column",
                                     name, want, name, want);
                            return fail(p, "%s", msg);
                        }
                        char *v2 = colname(p);
                        if (!v2) return *p->err ? -1 : fail(p, "%s(aes()) expects a column name", name);
                        skip_ws(p);
                        if (*p->s != ')') return fail(p, "%s(aes()) takes one mapping", name);
                        p->s++;
                        free(l->icept_col); l->icept_col = v2;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                        continue;
                    }
                    /* one layer-level mapping IS supported, because it
                     * names a column rather than a scale: aes(y=other), the
                     * long spelling of the y= option. Anything else still
                     * goes in the one top-level aes(). */
                    if (se) {
                        const char *save = p->s;
                        p->s++; skip_ws(p);               /* past '(' */
                        char *k2 = ident(p);
                        skip_ws(p);
                        if (k2 && !strcmp(k2, "y") && *p->s == '=') {
                            p->s++; skip_ws(p);
                            char *v2 = ident(p);
                            skip_ws(p);
                            if (v2 && *p->s == ')') {
                                p->s++;
                                free(k2); free(l->ycol); l->ycol = v2;
                                skip_ws(p);
                                if (*p->s == ',') { p->s++; skip_ws(p); }
                                continue;
                            }
                            free(v2);
                        }
                        free(k2);
                        p->s = save;
                    }
                    {
                        char msg[CP_ERRLEN];
                        snprintf(msg, sizeof msg, "%s(aes(...)) is not implemented: "
                                 "layer-level mappings go in the one top-level "
                                 "aes(), e.g. `aes(x, y, colour=g) + geom_point()`%s",
                                 name, se ? "; aes(y=col) alone is accepted, and "
                                            "names a different y column" : "");
                        return fail(p, "%s", msg);
                    }
                }
                if (!key || expect(p, '='))
                    return fail(p, "%s() takes key=value arguments: colour=/fill=, alpha=, "
                                "linetype=, and the geom's own options", name);
                skip_ws(p);
                if (gt == GEOM_HISTOGRAM && !strcmp(key, "bins")) {
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || v < 1 || v > 10000 || v != (int)v)
                        return fail(p, "geom_histogram(bins=...) must be a whole number 1..10000", "");
                    p->s = end;
                    l->bins = (int)v;
                } else if (gt == GEOM_HISTOGRAM
                           && (!strcmp(key, "binwidth") || !strcmp(key, "breaks")
                               || !strcmp(key, "boundary") || !strcmp(key, "center")
                               || !strcmp(key, "closed") || !strcmp(key, "position"))) {
                    return fail(p, "geom_histogram(%s=) is not implemented; only bins=N "
                                "chooses the binning", key);
                } else if ((gt == GEOM_LINE || gt == GEOM_SMOOTH || gt == GEOM_SEGMENT
                            || gt == GEOM_HLINE || gt == GEOM_VLINE || gt == GEOM_ABLINE
                            || gt == GEOM_ERRORBAR || gt == GEOM_LINERANGE
                            || gt == GEOM_BOXPLOT || gt == GEOM_DENSITY || gt == GEOM_RIDGES)
                           && (!strcmp(key, "size") || !strcmp(key, "linewidth"))) {
                    /* the stroke width of a line geom, in ggplot's linewidth
                     * units (0.5 = geom_line's default, 1 = geom_smooth's).
                     * size= is the pre-3.4 spelling and means the same. */
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || !(v > 0)) {
                        char msg[CP_ERRLEN];
                        snprintf(msg, sizeof msg, "%s(%s=) expects a number > 0, in "
                                 "ggplot linewidth units (0.5 is geom_line's default)",
                                 name, key);
                        return fail(p, "%s", msg);
                    }
                    p->s = end;
                    l->line_lw = v;
                } else if ((gt == GEOM_SEGMENT || gt == GEOM_LINE) && !strcmp(key, "arrow")) {
                    /* grid's arrow(angle = 30, length = unit(0.25, "inches"),
                     * ends = "last", type = "open"), with ggplot's defaults */
                    skip_ws(p);
                    char *f = ident(p);
                    if (!f || strcmp(f, "arrow") || expect(p, '(')) { free(f);
                        return fail(p, "%s(arrow=) expects arrow(length=unit(4, \"pt\"), "
                                    "angle=30, ends=\"last\", type=\"open\")", name); }
                    free(f);
                    l->arrow_ends = 1; l->arrow_len = 18; l->arrow_angle = 30;
                    l->arrow_closed = 0;
                    skip_ws(p);
                    while (*p->s != ')') {
                        char *k = ident(p);
                        if (!k || expect(p, '=')) { free(k);
                            return fail(p, "arrow() takes key=value arguments%s", ""); }
                        skip_ws(p);
                        if (!strcmp(k, "length")) {
                            if (parse_unit_pt(p, "arrow(length", &l->arrow_len)) { free(k); return -1; }
                            if (!(l->arrow_len > 0)) { free(k);
                                return fail(p, "arrow(length=) must be > 0%s", ""); }
                        } else if (!strcmp(k, "angle")) {
                            char *end;
                            double v = strtod(p->s, &end);
                            if (end == p->s || !(v > 0 && v < 90)) { free(k);
                                return fail(p, "arrow(angle=) expects degrees between 0 and 90%s", ""); }
                            p->s = end; l->arrow_angle = v;
                        } else if (!strcmp(k, "ends") || !strcmp(k, "type")) {
                            char *v = string_lit(p);
                            int ok = 1;
                            if (!v) ok = 0;
                            else if (k[0] == 'e') {
                                if (!strcmp(v, "last")) l->arrow_ends = 1;
                                else if (!strcmp(v, "first")) l->arrow_ends = 2;
                                else if (!strcmp(v, "both")) l->arrow_ends = 3;
                                else ok = 0;
                            } else {
                                if (!strcmp(v, "open")) l->arrow_closed = 0;
                                else if (!strcmp(v, "closed")) l->arrow_closed = 1;
                                else ok = 0;
                            }
                            free(v);
                            if (!ok) { int r = fail(p, "%s", k[0] == 'e'
                                ? "arrow(ends=) expects \"last\", \"first\" or \"both\""
                                : "arrow(type=) expects \"open\" or \"closed\""); free(k); return r; }
                        } else {
                            char msg[CP_ERRLEN];
                            snprintf(msg, sizeof msg, "arrow(%s=) is not implemented; "
                                     "length=, angle=, ends=, type= are", k);
                            free(k);
                            return fail(p, "%s", msg);
                        }
                        free(k);
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                    }
                    p->s++;
                } else if (gt == GEOM_BOXPLOT && !strcmp(key, "fatten")) {
                    /* ggplot's median emphasis: the median line is drawn at
                     * linewidth x fatten (default 2) */
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || !(v > 0))
                        return fail(p, "geom_boxplot(fatten=) expects a number > 0 "
                                    "(2 is ggplot's default)%s", "");
                    p->s = end;
                    l->box_fatten = v;
                } else if (!strcmp(key, "color") || !strcmp(key, "colour") || !strcmp(key, "fill")) {
                    char *v = string_lit(p);
                    Col cv;
                    if (!v || parse_color(v, &cv))
                        return fail(p, "bad colour for `%s`", key);
                    int is_f = key[0] == 'f';
                    if (is_f) { l->fill_c = cv; l->has_fill_c = 1; }
                    /* on a point or a tile, fill= and colour= are the body and
                     * the outline: a fill= never overwrites a colour= given
                     * before it (elsewhere the last one wins) */
                    int pt = gt == GEOM_POINT || gt == GEOM_JITTER
                          || gt == GEOM_TILE;    /* a tile's colour= is its border */
                    if (!(pt && is_f && l->has_color && !l->color_is_fill)) {
                        l->color = cv; l->has_color = 1; l->color_is_fill = is_f;
                    }
                } else if ((se || gt == GEOM_TILE || gt == GEOM_HLINE || gt == GEOM_VLINE
                            || gt == GEOM_LINERANGE || gt == GEOM_ERRORBAR)
                           && !strcmp(key, "data")) {
                    l->data = string_lit(p);
                    if (!l->data) return fail(p, "data= expects a quoted path", "");
                } else if (se && !strcmp(key, "y")) {
                    l->ycol = ident(p);
                    if (!l->ycol) return fail(p, "y= expects a column name", "");
                } else if (gt == GEOM_SMOOTH && !strcmp(key, "span")) {
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || v <= 0 || v > 1)
                        return fail(p, "span= expects a fraction in (0, 1]", "");
                    p->s = end; l->span = v;
                } else if (gt == GEOM_SMOOTH && !strcmp(key, "se")) {
                    int b;
                    if (parse_bool(p, &b)) return fail(p, "se= expects TRUE or FALSE", "");
                    /* ggplot defaults se=TRUE. The ribbon is not implemented, and
                     * quietly drawing the line without it would be a figure that
                     * claims less uncertainty than the caller asked to see. */
                    if (b)
                        return fail(p, "geom_smooth(se=TRUE) is not implemented -- "
                                    "the confidence ribbon is missing, not hidden; "
                                    "pass se=FALSE for the fitted line alone", "");
                    l->se_given = 1;
                } else if (gt == GEOM_RIDGES && !strcmp(key, "scale")) {
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || !(v > 0) || !isfinite(v))
                        return fail(p, "geom_density_ridges(scale=) expects a number > 0%s", "");
                    p->s = end;
                    l->ridge_scale = v;
                } else if ((gt == GEOM_DENSITY || gt == GEOM_RIDGES) && !strcmp(key, "bw")) {
                    l->bw = strtod(p->s, (char **)&p->s);
                    if (!(l->bw > 0) || !isfinite(l->bw)) return fail(p, "geom_density(bw=...) must be > 0", "");
                } else if (gt == GEOM_DENSITY && !strcmp(key, "trim")) {
                    if (parse_bool(p, &l->trim))
                        return fail(p, "geom_density(trim=) expects TRUE or FALSE", "");
                } else if ((gt == GEOM_DENSITY || gt == GEOM_RIDGES) && !strcmp(key, "adjust")) {
                    l->adjust = strtod(p->s, (char **)&p->s);
                    if (!(l->adjust > 0) || !isfinite(l->adjust)) return fail(p, "geom_density(adjust=...) must be > 0", "");
                } else if ((gt == GEOM_HLINE && !strcmp(key, "yintercept"))
                           || (gt == GEOM_VLINE && !strcmp(key, "xintercept"))) {
                    /* an empty value read as 0 and a c(...) as its first
                     * element -- both drew a line nobody asked for */
                    if (p->s[0] == 'c' && p->s[1] == '(')
                        return fail(p, "%s= takes one value; repeat the layer for "
                                    "several (+ geom_hline(yintercept=10) + geom_hline(yintercept=20))", key);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s) return fail(p, "%s= needs a number", key);
                    p->s = end;
                    l->intercept = v; l->has_intercept = 1;
                } else if (gt == GEOM_ABLINE && !strcmp(key, "slope")) {
                    l->slope = strtod(p->s, (char **)&p->s); l->has_slope = 1;
                    if (!isfinite(l->slope)) return fail(p, "slope= must be finite", "");
                } else if (gt == GEOM_ABLINE && !strcmp(key, "intercept")) {
                    l->intercept = strtod(p->s, (char **)&p->s); l->has_intercept = 1;
                    if (!isfinite(l->intercept)) return fail(p, "intercept= must be finite", "");
                } else if ((gt == GEOM_TEXT || gt == GEOM_LABEL) && !strcmp(key, "size")) {
                    l->txt_size = strtod(p->s, (char **)&p->s);
                    if (!(l->txt_size > 0) || !isfinite(l->txt_size)) return fail(p, "geom_text(size=...) must be > 0", "");
                } else if (gt == GEOM_BOXPLOT
                           && (!strcmp(key, "outlier.shape")
                               || !strcmp(key, "outliers"))) {
                    /* ggplot spells it outlier.shape=NA; the only value that
                     * changes anything here is "no outliers", so accept NA and
                     * the booleans and reject a shape we cannot draw. */
                    char *v = word(p);
                    if (!v) return fail(p, "outlier.shape= expects NA, TRUE or FALSE", "");
                    if (!strcmp(v, "NA") || !strcmp(v, "FALSE") || !strcmp(v, "false")
                        || !strcmp(v, "F") || !strcmp(v, "0")
                        || !strcmp(v, "none") || !strcmp(v, "off"))
                        l->no_outliers = 1;
                    else if (!strcmp(v, "TRUE") || !strcmp(v, "true")
                             || !strcmp(v, "T") || !strcmp(v, "1") || !strcmp(v, "on"))
                        l->no_outliers = 0;
                    else return fail(p, "outlier.shape=%s not understood; "
                                     "cinderplot draws one outlier shape, so only "
                                     "NA/FALSE (hide) and TRUE (show) apply", v);
                } else if (gt == GEOM_JITTER
                           && (!strcmp(key, "width") || !strcmp(key, "height"))) {
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || v < 0)
                        return fail(p, "%s= expects a non-negative number", key);
                    p->s = end;
                    if (key[0] == 'w') l->jitter_w = v; else l->jitter_h = v;
                } else if (gt == GEOM_JITTER && !strcmp(key, "seed")) {
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s) return fail(p, "seed= expects a number", "");
                    p->s = end;
                    l->jitter_seed = (unsigned)v; l->has_jitter_seed = 1;
                } else if ((gt == GEOM_POINT || gt == GEOM_JITTER)
                           && !strcmp(key, "size")) {
                    l->point_size = strtod(p->s, (char **)&p->s);
                    if (!(l->point_size > 0) || !isfinite(l->point_size)) return fail(p, "geom_point(size=...) must be > 0", "");
                } else if ((gt == GEOM_POINT || gt == GEOM_JITTER)
                           && (!strcmp(key, "shape") || !strcmp(key, "pch"))) {
                    /* a constant glyph: the solid circle (16/19/20, the
                     * default) or a FILLED glyph 21..25 -- circle, square,
                     * diamond, triangle, down-triangle -- whose body takes
                     * fill= and outline colour=, as ggplot2's */
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || v != (int)v
                        || !(v == 16 || v == 19 || v == 20 || (v >= 21 && v <= 25)))
                        return fail(p, "geom_point(shape=) supports 16/19/20 (solid "
                                    "circle) and 21-25 (filled circle, square, "
                                    "diamond, triangle, down-triangle with an "
                                    "outline)%s", "");
                    p->s = end;
                    l->pt_shape = (int)v;
                } else if ((gt == GEOM_POINT || gt == GEOM_JITTER) && !strcmp(key, "stroke")) {
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || !(v >= 0) || !isfinite(v))
                        return fail(p, "geom_point(stroke=) expects a number >= 0%s", "");
                    p->s = end;
                    l->pt_stroke = v > 0 ? v : -1;      /* 0 = no outline */
                } else if ((gt == GEOM_POINT || gt == GEOM_JITTER)
                           && (!strcmp(key, "raster")
                                             || !strcmp(key, "rasterise")
                                             || !strcmp(key, "rasterize"))) {
                    /* ggrastr spelling, plus both -ise/-ize, since the point of
                     * the grammar is that ggplot2 habits transfer. */
                    if (parse_bool(p, &l->raster))
                        return fail(p, "geom_point(raster=) expects TRUE or FALSE", "");
                } else if (gt == GEOM_ERRORBAR && (!strcmp(key, "width")
                                                   || !strcmp(key, "height"))) {
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || !(v > 0))
                        return fail(p, "geom_errorbar(width=) expects a number > 0", "");
                    p->s = end;
                    l->eb_width = v;
                } else if (gt == GEOM_TILE && !strcmp(key, "linewidth")) {
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || !(v > 0))
                        return fail(p, "geom_tile(linewidth=) expects a number > 0", "");
                    p->s = end;
                    l->tile_lw = v;
                } else if (gt == GEOM_TEXT && !strcmp(key, "angle")) {
                    if (l->repel)
                        return fail(p, "geom_text_repel(angle=) is not "
                                    "implemented: repel measures unrotated "
                                    "extents", "");
                    l->txt_angle = strtod(p->s, (char **)&p->s);
                } else if (gt == GEOM_LABEL && !strcmp(key, "angle")) {
                    return fail(p, "geom_label(angle=) is not implemented: the "
                                "background box does not rotate; use "
                                "geom_text(angle=)", "");
                } else if (gt == GEOM_TEXT && !strcmp(key, "hjust")) {
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || v < 0 || v > 1)
                        return fail(p, "hjust= takes 0..1", "");
                    p->s = end;
                    l->txt_hjust = v; l->has_txt_hjust = 1;
                } else if ((gt == GEOM_TEXT || gt == GEOM_LABEL) && !strcmp(key, "vjust")) {
                    /* ggplot2's vjust in text heights: 0 rests the text on y,
                     * 1 hangs it below, -0.6 lifts it clear of a dot at y.
                     * Any finite value, as ggplot takes */
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || !isfinite(v))
                        return fail(p, "vjust= expects a number (0 = text rests on y, "
                                    "1 = hangs below, negative lifts it)", "");
                    p->s = end;
                    l->txt_vjust = v; l->has_txt_vjust = 1;
                } else if ((gt == GEOM_TEXT || gt == GEOM_LABEL)
                           && (!strcmp(key, "nudge_x") || !strcmp(key, "nudge_y"))) {
                    /* a number, or c(...) with one offset per data row (as
                     * ggplot2 takes a vector): moves single labels off a
                     * point or an arrow they would sit on */
                    int isx = key[6] == 'x';
                    if (p->s[0] == 'c' && p->s[1] == '(') {
                        p->s += 2;
                        int cap = 16, nv = 0;
                        double *vv = cp_xmalloc(cap * sizeof(double));
                        for (;;) {
                            skip_ws(p);
                            if (*p->s == ')') { p->s++; break; }
                            char *end;
                            double v = strtod(p->s, &end);
                            if (end == p->s || !isfinite(v)) { free(vv);
                                return fail(p, "%s=c(...) expects finite numbers", key); }
                            p->s = end;
                            if (nv == cap) { cap *= 2; vv = cp_xrealloc(vv, cap * sizeof(double)); }
                            vv[nv++] = v;
                            skip_ws(p);
                            if (*p->s == ',') { p->s++; continue; }
                            if (*p->s == ')') { p->s++; break; }
                            free(vv); return fail(p, "expected , or ) in %s=c(...)", key);
                        }
                        if (nv == 0) { free(vv); return fail(p, "%s=c() is empty", key); }
                        if (isx) { l->nudge_xv = vv; l->n_nudge_xv = nv; }
                        else { l->nudge_yv = vv; l->n_nudge_yv = nv; }
                    } else {
                        double v = strtod(p->s, (char **)&p->s);
                        if (!isfinite(v)) return fail(p, "%s= must be finite", key);
                        if (isx) l->nudge_x = v; else l->nudge_y = v;
                    }
                } else if (l->hex && !strcmp(key, "stat")) {
                    skip_ws(p);
                    char *v = *p->s == '"' ? string_lit(p) : ident(p);
                    int id = v && !strcmp(v, "identity");
                    int bin = v && (!strcmp(v, "binhex") || !strcmp(v, "bin_hex"));
                    free(v);
                    if (!id && !bin)
                        return fail(p, "geom_hex(stat=) is \"binhex\" (the default: count "
                                    "the points per hexagon) or \"identity\" (one hexagon "
                                    "per row at (x, y))%s", "");
                    l->hex_identity = id;
                } else if (l->hex && !strcmp(key, "bins")) {
                    skip_ws(p);
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || !(v >= 1 && v <= 1000) || v != floor(v))
                        return fail(p, "geom_hex(bins=) expects a whole number 1..1000%s", "");
                    p->s = end;
                    l->hex_bins = (int)v;
                } else if (l->hex && !strcmp(key, "binwidth")) {
                    skip_ws(p);
                    if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
                    else return fail(p, "geom_hex(binwidth=) expects c(x, y)%s", "");
                    double a = strtod(p->s, (char **)&p->s);
                    skip_ws(p); if (*p->s == ',') p->s++;
                    double b = strtod(p->s, (char **)&p->s);
                    skip_ws(p);
                    if (*p->s != ')' || !(a > 0) || !(b > 0) || !isfinite(a) || !isfinite(b))
                        return fail(p, "geom_hex(binwidth=) expects c(x, y), both > 0%s", "");
                    p->s++;
                    l->hex_bw_x = a; l->hex_bw_y = b;
                } else if (l->hex && !strcmp(key, "offset")) {
                    if (parse_bool(p, &l->hex_offset))
                        return fail(p, "geom_hex(offset=) expects TRUE or FALSE%s", "");
                } else if (!strcmp(key, "show.legend") || !strcmp(key, "show_legend")) {
                    /* ggplot2: FALSE keeps the layer out of every legend's
                     * key glyphs (a range bar under a point keyed by colour) */
                    int on = 1;
                    if (parse_bool(p, &on))
                        return fail(p, "show.legend= expects TRUE or FALSE%s", "");
                    l->no_legend = !on;
                } else if (!strcmp(key, "alpha")) {
                    /* ggplot2's alpha: the first thing anyone reaches for on a
                     * large scatter, where an opaque overplot hides where the
                     * mass actually is. Applies to the layer's marks/lines/bars. */
                    l->alpha = strtod(p->s, (char **)&p->s);
                    if (!(l->alpha > 0 && l->alpha <= 1))
                        return fail(p, "alpha= must be in (0, 1]", "");
                } else if (!strcmp(key, "linetype")) {
                    /* "dashed"/"dotted" carry a convention -- a dashed rule reads
                     * as an annotation rather than as fitted data, which matters
                     * for a y=x reference on a Q-Q plot. */
                    char *v = *p->s == '"' ? string_lit(p) : ident(p);
                    if (!v) return fail(p, "linetype= expects \"solid\", \"dashed\" or \"dotted\"", "");
                    if (!strcmp(v, "solid")) l->dash = 0;
                    else if (!strcmp(v, "dashed")) l->dash = 1;
                    else if (!strcmp(v, "dotted")) l->dash = 2;
                    else { free(v); return fail(p, "linetype= supports \"solid\", \"dashed\", \"dotted\"", ""); }
                    free(v);
                } else return fail(p, "layer option `%s` not implemented", key);
                skip_ws(p);
                if (*p->s == ',') { p->s++; skip_ws(p); }
            }
        }
        if (expect(p, ')')) return -1;
        if (l->hex && l->hex_identity && (l->hex_bins || l->hex_bw_x > 0))
            return fail(p, "geom_hex(bins=/binwidth=) size the bins; stat=\"identity\" "
                        "draws the rows as given%s", "");
        if (l->hex && !l->hex_identity && l->hex_offset)
            return fail(p, "geom_hex(offset=) staggers a grid for stat=\"identity\"; the "
                        "binned hexagons are staggered already%s", "");
        if (l->hex && !l->hex_identity && !l->hex_bins) l->hex_bins = 30;
        if (l->hex && (l->data || l->fill_col))
            return fail(p, "geom_hex() takes the main data and its fill= mapping; "
                        "data= and aes(fill=) are geom_tile()'s ring-plot forms%s", "");
        if (l->has_txt_vjust && l->txt_angle != 0)
            return fail(p, "geom_text(vjust=) with angle= is not implemented (the "
                        "rotated frame centres vertically); use nudge_y= instead", "");
        /* a reference line with no position parsed and drew nothing */
        if (gt == GEOM_HLINE && !l->has_intercept && !l->icept_col)
            return fail(p, l->data ? "geom_hline(data=) needs aes(yintercept=col) naming "
                        "the column that holds the intercepts%s"
                        : "geom_hline() needs yintercept=%s", "");
        if (gt == GEOM_VLINE && !l->has_intercept && !l->icept_col)
            return fail(p, l->data ? "geom_vline(data=) needs aes(xintercept=col) naming "
                        "the column that holds the intercepts%s"
                        : "geom_vline() needs xintercept=%s", "");
        return 0;
    }
    int log_scale = !strcmp(name, "scale_x_log10") || !strcmp(name, "scale_y_log10")
                 || !strcmp(name, "scale_x_log2") || !strcmp(name, "scale_y_log2");
    if (log_scale) {
        /* a log axis takes the continuous scale's arguments (limits=,
         * breaks=, labels=, expand=, ...); breaks= are data values, placed at
         * their logs -- axis_breaks() does the rest */
        int base = name[strlen(name) - 1] == '2' ? 2 : 10;
        if (name[6] == 'x') spec->log_x = base; else spec->log_y = base;
    }
    int rev_scale = !strcmp(name, "scale_x_reverse") || !strcmp(name, "scale_y_reverse");
    if (rev_scale) {                     /* ggplot2's reverse_trans: high to low */
        if (name[6] == 'x') spec->rev_x = 1; else spec->rev_y = 1;
    }
    if (log_scale || rev_scale
        || !strcmp(name, "scale_x_continuous") || !strcmp(name, "scale_y_continuous")) {
        int isx = (name[6] == 'x');
        skip_ws(p);
        while (*p->s != ')') {                        /* labels=percent, limits=c(lo,hi) */
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad scale_*_continuous argument", "");
            skip_ws(p);
            if (!strcmp(key, "labels")) {
                skip_ws(p);
                if (p->s[0] == 'c' && p->s[1] == '(') {
                    /* labels=c("B01", ...): explicit tick text, paired 1:1
                     * with breaks= — so a category label row can BE the axis
                     * instead of duplicating a meaningless numeric one. The
                     * pairing is checked once the whole scale is parsed,
                     * since the two keys may come in either order. */
                    p->s += 2;
                    char **la = isx ? spec->x_break_labs : spec->y_break_labs;
                    int *nla = isx ? &spec->n_x_break_labs : &spec->n_y_break_labs;
                    *nla = 0;
                    for (;;) {
                        skip_ws(p);
                        if (*p->s == ')') { p->s++; break; }
                        char *v = string_lit(p);
                        if (!v) return fail(p, "labels=c(...) expects quoted strings", "");
                        if (*nla >= MAX_BREAKS)
                            return fail(p, "labels=c(...) holds at most 256 values", "");
                        la[(*nla)++] = v;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; continue; }
                        if (*p->s == ')') { p->s++; break; }
                        return fail(p, "expected , or ) in labels=c(...)", "");
                    }
                    if (*nla == 0) return fail(p, "labels=c() is empty", "");
                } else {
                    char *v = ident(p);
                    if (!v) return fail(p, "labels= expects percent or c(...)", "");
                    if (!strcmp(v, "percent") || !strcmp(v, "scales_percent")) {
                        if (isx) spec->x_pct = 1; else spec->y_pct = 1;
                    } else return fail(p, "labels=%s not implemented; supported: "
                                       "percent, c(\"...\", ...)", v);
                }
            } else if (!strcmp(key, "limits")) {
                if (!(p->s[0] == 'c' && p->s[1] == '(')) return fail(p, "limits= expects c(lo, hi)", "");
                double lo, hi;
                g_lim_any_order = rev_scale;
                int lrc = parse_lim_pair(p, "limits=", &lo, &hi);
                g_lim_any_order = 0;
                if (lrc) return -1;
                if (isx) { spec->xlim_lo = lo; spec->xlim_hi = hi; spec->has_xlim = 1; }
                else     { spec->ylim_lo = lo; spec->ylim_hi = hi; spec->has_ylim = 1; }
            } else if (!strcmp(key, "breaks")) {
                /* Explicit tick positions. The automatic ones are chosen for a
                 * readable count, not a readable WIDTH -- a genomic coordinate
                 * prints 202004000 and the labels collide, which is otherwise
                 * only fixable by rescaling the data. */
                if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
                else return fail(p, "breaks= expects c(a, b, ...)", "");
                double *br = isx ? spec->x_breaks : spec->y_breaks;
                int *nbr = isx ? &spec->n_x_breaks : &spec->n_y_breaks;
                *nbr = 0;
                for (;;) {
                    skip_ws(p);
                    if (*p->s == ')') { p->s++; break; }
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s) return fail(p, "bad number in breaks=c(...)", "");
                    p->s = end;
                    if (*nbr >= MAX_BREAKS)
                        return fail(p, "breaks=c(...) holds at most 256 values", "");
                    br[(*nbr)++] = v;
                    skip_ws(p);
                    if (*p->s == ',') { p->s++; continue; }
                    if (*p->s == ')') { p->s++; break; }
                    return fail(p, "expected , or ) in breaks=c(...)", "");
                }
                if (*nbr == 0) return fail(p, "breaks=c() is empty", "");
            } else if (!strcmp(key, "expand")) {
                skip_ws(p);
                if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
                else return fail(p, "expand= expects c(mult, add)", "");
                double m2 = strtod(p->s, (char **)&p->s);
                skip_ws(p); if (*p->s == ',') p->s++;
                double a2 = strtod(p->s, (char **)&p->s);
                if (!isfinite(m2) || !isfinite(a2)) return fail(p, "expand= must be finite numbers", "");
                skip_ws(p); if (*p->s == ')') p->s++;
                if (m2 < 0 || a2 < 0)
                    return fail(p, "expand= values must be >= 0", "");
                if (isx) { spec->x_exp_mult = m2; spec->x_exp_add = a2; spec->has_x_expand = 1; }
                else     { spec->y_exp_mult = m2; spec->y_exp_add = a2; spec->has_y_expand = 1; }
            } else if (!strcmp(key, "trans") || !strcmp(key, "transform")) {
                /* scale_*_continuous(trans="reverse" | "log10" | "log2"),
                 * the spellings of scale_*_reverse() / scale_*_log10() */
                char *v = string_lit(p);
                if (!v) return fail(p, "trans= expects a quoted name%s", "");
                if (!strcmp(v, "reverse")) { if (isx) spec->rev_x = 1; else spec->rev_y = 1; }
                else if (!strcmp(v, "log10") || !strcmp(v, "log2")) {
                    int b = v[3] == '2' ? 2 : 10;
                    if (isx) spec->log_x = b; else spec->log_y = b;
                } else {
                    char msg[CP_ERRLEN];
                    snprintf(msg, sizeof msg, "trans=\"%s\" not implemented on an axis "
                             "(reverse, log10, log2)", v);
                    free(v);
                    return fail(p, "%s", msg);
                }
                free(v);
            } else if (!strcmp(key, "angle")) {
                /* tilted tick text on a numeric axis: a jittered strip plot
                 * puts category names on a continuous x through labels=c(),
                 * and long names need the lean the discrete scale has */
                double v = strtod(p->s, (char **)&p->s);
                if (!(v >= 0 && v <= 90))
                    return fail(p, "angle= must be between 0 and 90", "");
                if (isx) spec->x_angle = v; else spec->y_angle = v;
            } else return fail(p, "scale_*_continuous option `%s` not implemented "
                               "(labels=percent, labels=c(...), limits=, breaks=, expand=, "
                               "angle=, trans=)", key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        /* labels=c(...) is text FOR the breaks; without a matching breaks=
         * there is nothing to pin each label to. Silently recycling or
         * truncating would mislabel ticks, which reads as wrong data. */
        {
            int nbr = isx ? spec->n_x_breaks : spec->n_y_breaks;
            int nla = isx ? spec->n_x_break_labs : spec->n_y_break_labs;
            if (nla && nla != nbr)
                return fail(p, "labels=c(...) needs a breaks=c(...) of the same "
                            "length in the same scale_*_continuous()", "");
        }
        if ((spec->rev_x && spec->log_x) || (spec->rev_y && spec->log_y))
            return fail(p, "a reversed log axis is not implemented; reverse or log, "
                        "not both%s", "");

        return expect(p, ')');
    }
    if (!strcmp(name, "xlim") || !strcmp(name, "ylim")) {   /* xlim(lo, hi) / ylim(lo, hi) */
        double lo, hi;
        if (parse_lim_pair(p, name[0] == 'x' ? "xlim()" : "ylim()", &lo, &hi))
            return -1;
        if (name[0] == 'x') { spec->xlim_lo = lo; spec->xlim_hi = hi; spec->has_xlim = 1; }
        else                { spec->ylim_lo = lo; spec->ylim_hi = hi; spec->has_ylim = 1; }
        return expect(p, ')');
    }
    if (!strcmp(name, "scale_x_genome")) {
        char *v = string_lit(p);
        if (!v) return fail(p, "scale_x_genome() expects a quoted seqinfo TSV path", "");
        spec->genome_seqinfo = v;
        return expect(p, ')');
    }
    if (!strcmp(name, "ideogram")) {
        char *v = string_lit(p);
        if (!v) return fail(p, "ideogram() expects a quoted cytoband TSV path", "");
        spec->ideogram_path = v;
        return expect(p, ')');
    }

    /* ---- track (locus-browser) mode ---- */
    if (!strcmp(name, "region")) {
        spec->region = raw_token(p);       /* chr:start-end; empty => infer from matrix() */
        return expect(p, ')');
    }
    if (!strcmp(name, "coverage")) { TrackObj *o = trk_new(p, spec, TRK_COVERAGE); return o ? parse_trk_args(p, o) : -1; }
    if (!strcmp(name, "interval")) { TrackObj *o = trk_new(p, spec, TRK_INTERVAL); return o ? parse_trk_args(p, o) : -1; }
    if (!strcmp(name, "genes"))    { TrackObj *o = trk_new(p, spec, TRK_GENES);    return o ? parse_trk_args(p, o) : -1; }
    if (!strcmp(name, "arcs"))     { TrackObj *o = trk_new(p, spec, TRK_ARCS);     return o ? parse_trk_args(p, o) : -1; }
    if (!strcmp(name, "matrix"))   { TrackObj *o = trk_new(p, spec, TRK_MATRIX);   return o ? parse_trk_args(p, o) : -1; }
    if (!strcmp(name, "cytoband")) { TrackObj *o = trk_new(p, spec, TRK_CYTOBAND); return o ? parse_trk_args(p, o) : -1; }
    if (!strcmp(name, "signal"))   { TrackObj *o = trk_new(p, spec, TRK_SIGNAL);   return o ? parse_trk_args(p, o) : -1; }

    /* ---- matrix (wheatmap) mode ---- */
    if (!strcmp(name, "heatmap")) {
        HMObj *o = hm_new(p, spec, HM_HEATMAP);
        if (!o) return -1;
        return parse_hm_args(p, o, 0);
    }
    if (!strcmp(name, "annotation")) {
        HMObj *o = hm_new(p, spec, HM_ANNOTATION);
        if (!o) return -1;
        int rc = parse_hm_args(p, o, 1);
        if (rc || !(o->ncolumns || o->columns_all)) return rc;
        return expand_annotation_columns(p, spec, (int)(o - spec->hobjs));
    }
    if (!strcmp(name, "legend")) {
        HMObj *o = hm_new(p, spec, HM_LEGEND);
        if (!o) return -1;
        o->place.kind = PL_RIGHT_OF;             /* sensible default */
        return parse_hm_args(p, o, 0);
    }
    if (!strcmp(name, "dendrogram")) {
        HMObj *o = hm_new(p, spec, HM_DENDROGRAM);
        if (!o) return -1;
        o->place.kind = PL_LEFT_OF;              /* default: row tree left */
        return parse_hm_args(p, o, 0);
    }
    if (!strcmp(name, "annotation_raster")) {
        if (spec->araster) return fail(p, "one annotation_raster() per figure%s", "");
        skip_ws(p);
        char *path = string_lit(p);
        if (!path) return fail(p, "annotation_raster() expects a quoted PNG path first "
                               "(ggplot2's raster argument)%s", "");
        spec->araster = path; spec->ar_alpha = 1;
        int got = 0;
        skip_ws(p);
        if (*p->s == ',') { p->s++; skip_ws(p); }
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad annotation_raster() argument%s", "");
            skip_ws(p);
            double *dst = !strcmp(key, "xmin") ? &spec->ar_x0 : !strcmp(key, "xmax") ? &spec->ar_x1
                        : !strcmp(key, "ymin") ? &spec->ar_y0 : !strcmp(key, "ymax") ? &spec->ar_y1 : NULL;
            if (dst) {
                /* a number, or -Inf/Inf: the panel's own edge */
                int neg = 0;
                if (*p->s == '-') { neg = 1; p->s++; }
                if (!strncmp(p->s, "Inf", 3)) { p->s += 3; *dst = neg ? -INFINITY : INFINITY; }
                else {
                    char *end;
                    double v = strtod(p->s, &end);
                    if (end == p->s || !isfinite(v))
                        return fail(p, "annotation_raster(%s=) expects a number or Inf", key);
                    p->s = end; *dst = neg ? -v : v;
                }
                got |= dst == &spec->ar_x0 ? 1 : dst == &spec->ar_x1 ? 2 : dst == &spec->ar_y0 ? 4 : 8;
            } else if (!strcmp(key, "interpolate") || !strcmp(key, "greyscale") || !strcmp(key, "grayscale")) {
                int on = 0;
                if (parse_bool(p, &on)) return fail(p, "%s= expects TRUE or FALSE", key);
                if (key[0] == 'i') spec->ar_interp = on; else spec->ar_grey = on;
            } else if (!strcmp(key, "alpha")) {
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0 && v <= 1))
                    return fail(p, "annotation_raster(alpha=) must be in (0, 1]%s", "");
                p->s = end; spec->ar_alpha = v;
            } else {
                char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "annotation_raster(%s=) not implemented (xmin=, xmax=, "
                         "ymin=, ymax=, interpolate=, greyscale=, alpha=)", key);
                return fail(p, "%s", msg);
            }
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        if (got != 15)
            return fail(p, "annotation_raster() needs xmin=, xmax=, ymin= and ymax= "
                        "(as ggplot2; -Inf/Inf for the panel edge)%s", "");
        return expect(p, ')');
    }
    if (!strcmp(name, "annotate")) {
        /* annotate("text", x=0.78, y=0.925, label="0.9"[, colour=][, size=])
         * / annotate("segment", x=, y=, xend=, yend=) / annotate("rect",
         * xmin=, xmax=, ymin=, ymax=): one literal mark, ggplot2's verb. */
        if (spec->nannos >= MAX_ANNOTATES)
            return fail(p, "too many annotate() calls (max 16)", "");
        Annotate *a = &spec->annos[spec->nannos];
        skip_ws(p);
        char *k = string_lit(p);
        if (!k || (strcmp(k, "text") && strcmp(k, "segment") && strcmp(k, "rect")
                   && strcmp(k, "point")))
            return fail(p, "annotate() expects (\"text\"|\"segment\"|\"rect\"|"
                        "\"point\", ...)", "");
        a->kind = k[0] == 't' ? ANNO_TEXT : k[0] == 's' ? ANNO_SEGMENT
                : k[0] == 'p' ? ANNO_POINT : ANNO_RECT;
        skip_ws(p);
        while (*p->s == ',') {
            p->s++;
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad annotate() argument", "");
            skip_ws(p);
            if (!strcmp(key, "label")) {
                a->label = string_lit(p);
                if (!a->label) return fail(p, "label= expects a quoted string", "");
            } else if (!strcmp(key, "colour") || !strcmp(key, "color")) {
                char *v = string_lit(p);
                if (!v || parse_color(v, &a->color))
                    return fail(p, "annotate() colour invalid (use names or #RRGGBB)", "");
                a->has_color = 1;
            } else if ((!strcmp(key, "x") || !strcmp(key, "y")) && *p->s == '"') {
                /* a level of a discrete axis: x="HCC" sits at that slot */
                char *v = string_lit(p);
                if (!v) return fail(p, "annotate() %s= expects a number or a quoted level", key);
                if (key[0] == 'x') { a->x_level = v; a->has_x = 1; }
                else { a->y_level = v; a->has_y = 1; }
            } else {
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s) return fail(p, "annotate() %s= expects a number", key);
                p->s = end;
                if (!strcmp(key, "x") || !strcmp(key, "xmin")) { a->x = v; a->has_x = 1; }
                else if (!strcmp(key, "y") || !strcmp(key, "ymin")) { a->y = v; a->has_y = 1; }
                else if (!strcmp(key, "xend") || !strcmp(key, "xmax")) { a->xend = v; a->has_xend = 1; }
                else if (!strcmp(key, "yend") || !strcmp(key, "ymax")) { a->yend = v; a->has_yend = 1; }
                else if (!strcmp(key, "size")) a->size = v;
                else if (!strcmp(key, "hjust")) {
                    if (v < 0 || v > 1) return fail(p, "hjust= takes 0..1", "");
                    a->hjust = v; a->has_hjust = 1;
                } else if (!strcmp(key, "vjust")) {
                    /* the text grob's vertical anchor is three-valued */
                    if (v != 0 && v != 0.5 && v != 1)
                        return fail(p, "vjust= takes 0, 0.5 or 1", "");
                    a->vjust = v; a->has_vjust = 1;
                } else if (!strcmp(key, "angle")) {
                    a->angle = v;        /* degrees CCW, ggplot semantics */
                }
                else return fail(p, "annotate() option `%s` not implemented; supported: "
                                 "x=, y=, xend=/xmax=, yend=/ymax=, label=, colour=, "
                                 "size=, hjust=, vjust=, angle=", key);
            }
            skip_ws(p);
        }
        if (expect(p, ')')) return -1;
        if (a->kind == ANNO_TEXT && (!a->has_x || !a->has_y || !a->label))
            return fail(p, "annotate(\"text\") needs x=, y= and label=", "");
        if (a->kind == ANNO_POINT && (!a->has_x || !a->has_y))
            return fail(p, "annotate(\"point\") needs x= and y=", "");
        if (a->kind == ANNO_POINT && (a->has_xend || a->has_yend))
            return fail(p, "annotate(\"point\") takes x= and y= only; xend=/yend= "
                        "belong on annotate(\"segment\")", "");
        if (a->kind != ANNO_TEXT && a->kind != ANNO_POINT
            && (!a->has_x || !a->has_y || !a->has_xend || !a->has_yend))
            return fail(p, a->kind == ANNO_SEGMENT
                        ? "annotate(\"segment\") needs x=, y=, xend= and yend="
                        : "annotate(\"rect\") needs xmin=, xmax=, ymin= and ymax=", "");
        if (a->kind != ANNO_TEXT && a->label)
            return fail(p, "label= belongs on annotate(\"text\")", "");
        if (a->kind != ANNO_TEXT && (a->has_hjust || a->has_vjust || a->angle != 0))
            return fail(p, "hjust=/vjust=/angle= belong on annotate(\"text\")", "");
        if (a->angle != 0 && a->has_vjust)
            return fail(p, "vjust= with angle= is not implemented (the rotated "
                        "frame centres vertically); nudge the coordinate instead", "");
        spec->nannos++;
        return 0;
    }
    if (!strcmp(name, "highlight")) {
        /* Three spellings, one verb:
         *   highlight("row","col"[, color=][, name=])      heatmap cell
         *   highlight(name=, row=, region=[, colour=][, linetype=][, label=])
         *                                                  matrix() track box
         *   highlight("boxes.tsv"[, name=])                 file of track boxes
         * The mode check at the end of dsl_parse pairs each form with its
         * mode; here only the shape is settled. */
        if (spec->nhls >= MAX_HIGHLIGHTS)
            return fail(p, "too many highlight() calls (max 64; the file form "
                        "highlight(\"boxes.tsv\") has no cap)", "");
        CellHighlight *h = &spec->hls[spec->nhls];
        memset(h, 0, sizeof *h);
        Col red = {1, 0, 0, 0};
        h->color = red;
        skip_ws(p);
        if (is_quote(p)) {                     /* positional: cell form or file form */
            char *first = string_lit(p);
            skip_ws(p);
            if (*p->s == ',') {
                const char *save = p->s;
                p->s++; skip_ws(p);
                if (is_quote(p)) {             /* ("row","col", ...) */
                    h->row = first;
                    h->col = string_lit(p);
                    skip_ws(p);
                } else p->s = save;            /* ("file", key=...) */
            }
            if (!h->row) h->file = first;
        }
        while (*p->s == ',' || (h->row == NULL && h->file == NULL && *p->s != ')')) {
            if (*p->s == ',') p->s++;
            skip_ws(p);
            char *key = ident(p);
            if (!key || expect(p, '='))
                return fail(p, "bad highlight() argument; forms: (\"row\",\"col\"), "
                            "(name=, row=, region=) or (\"boxes.tsv\", name=)", "");
            skip_ws(p);
            if (!strcmp(key, "color") || !strcmp(key, "colour")) {
                char *v = string_lit(p);
                if (!v || parse_color(v, &h->color))
                    return fail(p, "highlight() colour invalid "
                                "(use names or #RRGGBB)", "");
            } else if (!strcmp(key, "name")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "name= expects a quoted string", "");
                h->target = v;
            } else if (!strcmp(key, "row")) {
                if (h->row) return fail(p, "highlight(): row given twice", "");
                char *v = string_lit(p);
                if (!v) return fail(p, "row= expects a quoted sample/row name", "");
                h->row = v;
            } else if (!strcmp(key, "region")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "region= expects a quoted \"chr:beg-end\"", "");
                if (region_parse(v, h->chrom, &h->beg, &h->end))
                    return fail(p, "highlight(region=\"%s\"): expected chr:beg-end", v);
                h->region = v;
            } else if (!strcmp(key, "linetype")) {
                char *v = *p->s == '"' ? string_lit(p) : ident(p);
                if (!v) return fail(p, "linetype= expects solid, dashed or dotted", "");
                if (!strcmp(v, "solid")) h->dash = 0;
                else if (!strcmp(v, "dashed")) h->dash = 1;
                else if (!strcmp(v, "dotted")) h->dash = 2;
                else return fail(p, "linetype `%s` not implemented on highlight(); "
                                 "solid, dashed or dotted", v);
            } else if (!strcmp(key, "label")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "label= expects a quoted string", "");
                h->label = v;
            } else if (!strcmp(key, "rows") || !strcmp(key, "cols")) {
                char **nm, **vv; int nn;
                if (parse_named_strs(p, &nm, &vv, &nn, key)) return -1;
                if (!nn) return fail(p, "%s=c() is empty", key);
                if (key[0] == 'r') { h->rows = vv; h->nrows = nn; }
                else { h->cols = vv; h->ncols = nn; }
            } else if (!strcmp(key, "linewidth") || !strcmp(key, "size")) {
                char *end; double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0)) return fail(p, "linewidth= expects a number > 0%s", "");
                p->s = end; h->lw = v;
            } else if (!strcmp(key, "inset")) {
                char *end; double v = strtod(p->s, &end);
                if (end == p->s || !(v >= 0)) return fail(p, "inset= expects a number of pt >= 0%s", "");
                p->s = end; h->inset = v;
            } else if (!strcmp(key, "halo")) {
                if (parse_bool(p, &h->halo)) return fail(p, "halo= expects TRUE or FALSE%s", "");
            } else if (!strcmp(key, "key")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "key= expects a quoted key label", "");
                h->key = v;
            } else return fail(p, "option `%s` not implemented on highlight(); "
                               "supported: colour=, name=, row=, region=, "
                               "linetype=, label=, rows=, cols=, linewidth=, "
                               "inset=, halo=, key=", key);
            skip_ws(p);
        }
        if (expect(p, ')')) return -1;
        if (h->file && (h->row || h->region || h->label || h->key))
            return fail(p, "highlight(\"file\") takes name=, colour=, linewidth=, "
                        "inset= and halo=; the rows, spans, labels and keys come "
                        "from the file", "");
        if ((h->col || h->nrows) && (h->inset > 0 || h->halo || h->key))
            return fail(p, "inset=, halo= and key= belong to the matrix() track "
                        "form of highlight()%s", "");
        if ((h->nrows > 0) != (h->ncols > 0))
            return fail(p, "highlight(rows=, cols=) boxes a block: give both, the rows "
                        "and the columns it spans%s", "");
        if (h->nrows && (h->col || h->row || h->region || h->file))
            return fail(p, "highlight(rows=, cols=) is the heatmap block form; it takes "
                        "no (\"row\",\"col\"), row=, region= or file%s", "");
        if (!h->file && !h->col && !h->region && !h->nrows)
            return fail(p, "highlight() needs a target: (\"row\",\"col\") for a "
                        "heatmap cell, rows=c(...) and cols=c(...) for a block, or "
                        "row= and region= for a matrix() track", "");
        if (!h->file && h->region && !h->row)
            return fail(p, "highlight(region=) needs row= (the sample to box)", "");
        if (h->col && (h->region || h->label || h->dash))
            return fail(p, "highlight(\"row\",\"col\") is the heatmap form; "
                        "region=/label=/linetype= belong to the track form", "");
        spec->nhls++;
        return 0;
    }
    if (!strcmp(name, "scale_shape_manual")) {
        /* values=c(level=pch, ...) -- R's pch codes: 16/19/20 circle,
         * 15 square, 17 triangle, 18 diamond, 25 down-triangle, 3 plus */
        skip_ws(p);
        char *key = ident(p);
        if (!key || strcmp(key, "values") || expect(p, '=')) { free(key);
            return fail(p, "scale_shape_manual() takes values=c(level=pch, ...)%s", ""); }
        free(key);
        skip_ws(p);
        if (!(p->s[0] == 'c' && p->s[1] == '(')) return fail(p, "values= expects c(...)%s", "");
        p->s += 2;
        spec->n_shape_pch = 0;
        for (;;) {
            skip_ws(p);
            if (*p->s == ')') { p->s++; break; }
            char *nm = NULL;
            const char *save = p->s;
            if (*p->s == '"') {
                char *s2 = string_lit(p); skip_ws(p);
                if (*p->s == '=') { p->s++; nm = s2; } else { free(s2); p->s = save; }
            } else {
                char *id = ident(p); skip_ws(p);
                if (id && *p->s == '=') { p->s++; nm = id; } else { free(id); p->s = save; }
            }
            skip_ws(p);
            char *end;
            double v = strtod(p->s, &end);
            if (end == p->s || v != (int)v || v < 0 || v > 25) { free(nm);
                return fail(p, "scale_shape_manual: values are pch codes 0-25%s", ""); }
            p->s = end;
            if (spec->n_shape_pch >= 32) { free(nm); return fail(p, "scale_shape_manual holds at most 32 values%s", ""); }
            spec->shape_pch[spec->n_shape_pch] = (int)v;
            spec->shape_pch_names[spec->n_shape_pch++] = nm;
            skip_ws(p);
            if (*p->s == ',') { p->s++; continue; }
            if (*p->s == ')') { p->s++; break; }
            return fail(p, "expected , or ) in values=c(...)%s", "");
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "new_scale_fill")) {
        /* ggnewscale: the fill scales given so far belong to the layers so
         * far; the ones after it to the layers after it */
        if (spec->nfsegs >= MAX_FILL_SEGS - 1)
            return fail(p, "too many new_scale_fill() calls (at most %d)", "7");
        fillseg_snapshot(spec, &spec->fsegs[spec->nfsegs++]);
        return expect(p, ')');
    }
    if (!strcmp(name, "scale_fill_manual") || !strcmp(name, "scale_colour_manual")
        || !strcmp(name, "scale_color_manual")) {
        spec->manual_fill = name[6] == 'f';
        int rc = parse_manual_scale(p, spec, name);
        if (!rc) {                                /* keep a copy per aesthetic */
            Col *dc = spec->manual_fill ? spec->fman_cols : spec->cman_cols;
            char **dn = spec->manual_fill ? spec->fman_names : spec->cman_names;
            memcpy(dc, spec->manual_cols, sizeof spec->manual_cols);
            memcpy(dn, spec->manual_names, sizeof spec->manual_names);
            if (spec->manual_fill) { spec->n_fman = spec->n_manual; spec->has_fman = 1; }
            else { spec->n_cman = spec->n_manual; spec->has_cman = 1; }
        }
        return rc;
    }
    if (!strcmp(name, "scale_fill_distiller") || !strcmp(name, "scale_colour_distiller")
        || !strcmp(name, "scale_color_distiller")) {
        FillScale *fs = name[6] == 'f' ? &spec->fill : &spec->colour_scale;
        if (name[6] == 'f') spec->has_fill = 1; else spec->has_colour_scale = 1;
        return parse_distiller(p, fs);
    }
    if (!strcmp(name, "scale_fill_brewer") || !strcmp(name, "scale_colour_brewer")
        || !strcmp(name, "scale_color_brewer"))
        return parse_brewer_discrete(p, spec);
    if (!strcmp(name, "scale_fill_identity") || !strcmp(name, "scale_colour_identity")
        || !strcmp(name, "scale_color_identity")) {
        /* the mapped column's values are the colours themselves — the
         * stopgap for one figure wanting several colour meanings until real
         * plot composition exists */
        spec->identity_scale = 1;
        return expect(p, ')');
    }
    if (!strncmp(name, "scale_fill_", 11)) {
        spec->has_fill = 1;
        return parse_grad_scale(p, &spec->fill, name + 11, "scale_fill_");
    }
    if (!strncmp(name, "scale_colour_", 13) || !strncmp(name, "scale_color_", 12)) {
        const char *k = name + (name[10] == 'u' ? 13 : 12);   /* colour vs color */
        spec->has_colour_scale = 1;
        return parse_grad_scale(p, &spec->colour_scale, k, "scale_colour_");
    }
    if (!strcmp(name, "venn")) {
        /* venn("membership.tsv", item=, set=[, n=][, colour=][, sets=c()]
         * [, set_colours=c()][, subtitle=c()][, labels=c()]) -- its own
         * mode: one row per (item, set) membership, optional per-row count
         * n (one dot per sample) and item colour. */
        spec->venn_mode = 1;
        skip_ws(p);
        if (*p->s == '"') {
            spec->data_path = string_lit(p);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad venn() argument", "");
            skip_ws(p);
            char **colslot = !strcmp(key, "item") ? &spec->venn_item
                           : !strcmp(key, "set") ? &spec->venn_set
                           : !strcmp(key, "n") ? &spec->venn_n
                           : !strcmp(key, "shape") ? &spec->venn_shape
                           : !strcmp(key, "colour") || !strcmp(key, "color") ? &spec->venn_colour
                           : NULL;
            if (colslot) {                       /* a column: bare or quoted */
                char *v = *p->s == '"' ? string_lit(p) : colname(p);
                if (!v) { free(key); return fail(p, "venn(): %s= expects a column name", key); }
                *colslot = v;
            } else if (!strcmp(key, "dot_size") || !strcmp(key, "dot_step")) {
                /* multipliers on the default dot radius / spacing (which
                 * follow base_size): smaller dots make the text read larger
                 * against the diagram, which is fitted to its contents */
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0) || !isfinite(v)) { free(key);
                    return fail(p, "dot_size=/dot_step= expect a multiplier > 0 (1 = default)%s", ""); }
                p->s = end;
                if (key[4] == 's' && key[5] == 'i') spec->venn_dot_size = v; else spec->venn_dot_step = v;
            } else if (!strcmp(key, "ncol") || !strcmp(key, "max_rows")) {
                /* wrap a one-set region's item list into columns: ncol= of
                 * them, or as many as keep each under max_rows= rows */
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || v < 1 || v != (int)v) { free(key);
                    return fail(p, "ncol=/max_rows= expect a positive whole number%s", ""); }
                p->s = end;
                if (key[0] == 'n') spec->venn_ncol = (int)v; else spec->venn_max_rows = (int)v;
            } else if (!strcmp(key, "captions")) {
                int on = 1;
                if (parse_bool(p, &on)) { free(key); return fail(p, "captions= expects TRUE or FALSE%s", ""); }
                spec->venn_no_captions = !on;
            } else if (!strcmp(key, "subtitle")) {
                /* "none" (or "") drops every subtitle; c("a", "") per set,
                 * an empty string dropping that set's line */
                if (*p->s == '"') {
                    char *v = string_lit(p);
                    if (!v) { free(key); return fail(p, "bad subtitle=%s", ""); }
                    if (strcmp(v, "none") && *v) { free(key); free(v);
                        return fail(p, "subtitle= expects \"none\" or c(...) per set%s", ""); }
                    spec->venn_subtitles = cp_xcalloc(4, sizeof(char *));
                    for (int i = 0; i < 4; i++) spec->venn_subtitles[i] = cp_xstrdup("");
                    spec->n_venn_subtitles = 4;
                    free(v);
                } else {
                    if (!(p->s[0] == 'c' && p->s[1] == '(')) { free(key);
                        return fail(p, "subtitle= expects c(\"...\", ...) or \"none\"%s", ""); }
                    p->s += 2;
                    spec->venn_subtitles = cp_xcalloc(4, sizeof(char *));
                    spec->n_venn_subtitles = 0;
                    for (;;) {
                        skip_ws(p);
                        if (*p->s == ')') { p->s++; break; }
                        char *v = string_lit(p);
                        if (!v) { free(key); return fail(p, "subtitle=c(...) expects quoted strings%s", ""); }
                        if (spec->n_venn_subtitles < 4) spec->venn_subtitles[spec->n_venn_subtitles++] = v;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; continue; }
                        if (*p->s == ')') { p->s++; break; }
                        free(key); return fail(p, "expected , or ) in subtitle=c(...)%s", "");
                    }
                }
            } else if (!strcmp(key, "sets")) {
                char ***dst = key[1] == 'e' ? &spec->venn_sets : &spec->venn_subtitles;
                int *nd = key[1] == 'e' ? &spec->n_venn_sets : &spec->n_venn_subtitles;
                if (parse_levels(p, dst, nd)) { free(key); return -1; }
            } else if (!strcmp(key, "outline") || !strcmp(key, "fill")) {
                /* ggvenn's stroke_color= / fill_color=: the ellipse edge and
                 * interior apart from set_colours= (which keeps the titles);
                 * one colour for every set or c(...) per set; fill="none"
                 * (or "transparent", NA) leaves the interior empty */
                int fl = key[0] == 'f';
                Col *dst = fl ? spec->venn_fill : spec->venn_outline;
                int *nd = fl ? &spec->n_venn_fill : &spec->n_venn_outline;
                if (p->s[0] == 'c' && p->s[1] == '(') {
                    p->s += 2;
                    char *nm[4];
                    if (parse_colour_values(p, dst, nm, 4, nd,
                                            fl ? "fill=c(...)" : "outline=c(...)")) {
                        free(key); return -1;
                    }
                    for (int i = 0; i < *nd; i++) free(nm[i]);
                } else if (fl && !strncmp(p->s, "NA", 2) && !isalnum((unsigned char)p->s[2])) {
                    p->s += 2; spec->venn_no_fill = 1;
                } else {
                    char *v = string_lit(p);
                    if (fl && v && (!strcmp(v, "none") || !strcmp(v, "transparent")))
                        spec->venn_no_fill = 1;
                    else if (!v || parse_color(v, &dst[0])) { free(key); free(v);
                        return fail(p, "%s", fl ? "fill= expects a colour, c(...) per set, or \"none\""
                                                : "outline= expects a colour or c(...) per set"); }
                    else *nd = 1;
                    free(v);
                }
            } else if (!strcmp(key, "fill_alpha")) {
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || !(v >= 0 && v <= 1)) { free(key);
                    return fail(p, "fill_alpha= expects a number from 0 (transparent) to 1%s", ""); }
                p->s = end;
                spec->venn_fill_alpha = v; spec->venn_fill_alpha_set = 1;
            } else if (!strcmp(key, "set_colours") || !strcmp(key, "set_colors")) {
                if (!(p->s[0] == 'c' && p->s[1] == '(')) { free(key);
                    return fail(p, "set_colours= expects c(\"#rrggbb\", ...)%s", ""); }
                p->s += 2;
                char *nm[4];
                if (parse_colour_values(p, spec->venn_set_cols, nm, 4,
                                        &spec->n_venn_set_cols, "set_colours=c(...)")) {
                    free(key); return -1;
                }
            } else if (!strcmp(key, "labels")) {
                if (!(p->s[0] == 'c' && p->s[1] == '(')) { free(key);
                    return fail(p, "labels= expects c(item=\"Label\", ...)%s", ""); }
                p->s += 2;
                spec->venn_labs = cp_xcalloc(256, sizeof(char *));
                spec->venn_lab_names = cp_xcalloc(256, sizeof(char *));
                if (parse_label_values(p, spec->venn_labs, spec->venn_lab_names, 256,
                                       &spec->n_venn_labs)) { free(key); return -1; }
            } else {
                char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "venn() option `%s` not implemented; supported: "
                         "item=, set=, n=, colour=, shape=, sets=, set_colours=, outline=, fill=, fill_alpha=, subtitle=, labels=, captions=, dot_size=, dot_step=, ncol=, max_rows=", key);
                free(key);
                return fail(p, "%s", msg);
            }
            free(key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "upset")) {
        /* upset("patterns.tsv", intersection=, set=, n=[, fill=][, sets=c()]
         * [, order="input"|"n"][, max=N][, set_size=TRUE]) -- its own mode:
         * one row per (intersection, member set), n repeated on each row. */
        spec->upset_mode = 1;
        skip_ws(p);
        if (*p->s == '"') {
            spec->data_path = string_lit(p);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad upset() argument", "");
            skip_ws(p);
            char **colslot = !strcmp(key, "intersection") ? &spec->up_inter
                           : !strcmp(key, "set") ? &spec->up_set
                           : !strcmp(key, "n") ? &spec->up_n
                           : !strcmp(key, "fill") ? &spec->up_fill
                           : NULL;
            if (colslot) {
                char *v = *p->s == '"' ? string_lit(p) : colname(p);
                if (!v) { free(key); return fail(p, "upset(): %s= expects a column name", key); }
                *colslot = v;
            } else if (!strcmp(key, "sets")) {
                if (parse_levels(p, &spec->up_sets, &spec->n_up_sets)) { free(key); return -1; }
            } else if (!strcmp(key, "order")) {
                char *v = *p->s == '"' ? string_lit(p) : ident(p);
                if (!v || (strcmp(v, "input") && strcmp(v, "n"))) { free(key); free(v);
                    return fail(p, "upset(order=) expects \"input\" (file order) or \"n\" (largest first)%s", ""); }
                spec->up_order_n = v[0] == 'n';
                free(v);
            } else if (!strcmp(key, "max")) {
                char *end; double v = strtod(p->s, &end);
                if (end == p->s || v < 1 || v != (int)v) { free(key);
                    return fail(p, "upset(max=) expects a positive whole number%s", ""); }
                p->s = end; spec->up_max = (int)v;
            } else if (!strcmp(key, "set_size")) {
                int on = 0;
                if (parse_bool(p, &on)) { free(key); return fail(p, "set_size= expects TRUE or FALSE%s", ""); }
                spec->up_set_size = on;
            } else {
                char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "upset() option `%s` not implemented; supported: "
                         "intersection=, set=, n=, fill=, sets=, order=, max=, set_size=", key);
                free(key);
                return fail(p, "%s", msg);
            }
            free(key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "chord")) {
        /* chord("links.csv"[, from=][, to=][, value=][, gap=][, alpha=]) —
         * a circlize-style chord diagram; its own mode, like the tree.
         * Sectors are the union of the from/to names, arc length
         * proportional to each sector's total flow; ribbons connect
         * sub-arcs, width proportional to value, coloured by source. */
        spec->chord_mode = 1;
        skip_ws(p);
        if (*p->s == '"') {
            spec->data_path = string_lit(p);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '=')) {
                /* name the token it choked on: "bad argument" alone sends
                 * the reader hunting through the whole call */
                char tok[64]; int k = 0;
                const char *q = p->s;
                while (q[k] && q[k] != ')' && q[k] != ',' && k < 40) { tok[k] = q[k]; k++; }
                tok[k] = 0;
                return fail(p, "chord() expects name=value arguments, got `%s`; supported: "
                            "from=, to=, value=, gap=, alpha=, order=, bipartite= "
                            "(e.g. chord(gap=2, alpha=0.6))", tok);
            }
            skip_ws(p);
            if (!strcmp(key, "from")) {
                spec->chord_from = string_lit(p);
                if (!spec->chord_from) return fail(p, "from= expects a quoted column name", "");
            } else if (!strcmp(key, "to")) {
                spec->chord_to = string_lit(p);
                if (!spec->chord_to) return fail(p, "to= expects a quoted column name", "");
            } else if (!strcmp(key, "value")) {
                spec->chord_value = string_lit(p);
                if (!spec->chord_value) return fail(p, "value= expects a quoted column name", "");
            } else if (!strcmp(key, "gap")) {
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || v < 0 || v >= 90)
                    return fail(p, "gap= expects degrees in [0, 90)", "");
                p->s = end;
                spec->chord_gap = v;
            } else if (!strcmp(key, "alpha")) {
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0 && v <= 1))
                    return fail(p, "alpha= must be in (0, 1]", "");
                p->s = end;
                spec->chord_alpha = v;
            } else if (!strcmp(key, "order")) {
                /* order=c("A", ...): the full sector list, circlize's order= */
                if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
                else return fail(p, "order= expects c(\"...\", ...)", "");
                spec->chord_order = cp_xmalloc(256 * sizeof(char *));
                spec->n_chord_order = 0;
                for (;;) {
                    skip_ws(p);
                    if (*p->s == ')') { p->s++; break; }
                    char *v = string_lit(p);
                    if (!v) return fail(p, "order=c(...) expects quoted names", "");
                    if (spec->n_chord_order >= 256)
                        return fail(p, "order=c(...) holds at most 256 sectors", "");
                    for (int i = 0; i < spec->n_chord_order; i++)
                        if (!strcmp(spec->chord_order[i], v))
                            return fail(p, "order=c(...): `%s` is listed twice; every "
                                        "sector goes exactly once", v);
                    spec->chord_order[spec->n_chord_order++] = v;
                    skip_ws(p);
                    if (*p->s == ',') { p->s++; continue; }
                    if (*p->s == ')') { p->s++; break; }
                    return fail(p, "expected , or ) in order=c(...)", "");
                }
            } else if (!strcmp(key, "bipartite")) {
                if (parse_bool(p, &spec->chord_bipartite))
                    return fail(p, "bipartite= expects TRUE or FALSE", "");
            } else return fail(p, "chord() option `%s` not implemented; supported: "
                               "from=, to=, value=, gap=, alpha=, order=, bipartite=", key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        if (expect(p, ')')) return -1;
        /* both prescribe the sector order; order= used to win silently */
        if (spec->n_chord_order && spec->chord_bipartite)
            return fail(p, "chord(): order= and bipartite=TRUE both fix the sector "
                        "order; give one (order= can list the from-group first)", "");
        return 0;
    }
    if (!strcmp(name, "coord_cartesian")) {
        /* only the expansion control is meaningful here (there is no zoom
         * yet): expand=FALSE zeroes both axes' expansion at once, the
         * frame-hugs-the-tiles spelling. */
        skip_ws(p);
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad coord_cartesian() argument", "");
            if (strcmp(key, "expand"))
                return fail(p, "coord_cartesian option `%s` not implemented "
                            "(expand=FALSE)", key);
            int b;
            if (parse_bool(p, &b) || b)
                return fail(p, "coord_cartesian supports only expand=FALSE", "");
            spec->x_exp_mult = spec->x_exp_add = 0; spec->has_x_expand = 1;
            spec->y_exp_mult = spec->y_exp_add = 0; spec->has_y_expand = 1;
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "coord_polar")) {
        /* radar ("spider") charts: a discrete x whose categories become
         * spokes, y as radius, geom_line() series drawn CLOSED, dashed rings
         * at the y breaks. With geom_tile() over a discrete x and y, the
         * dartboard: annulus sectors, x as the angle, y as the ring. */
        spec->polar = 1;
        spec->polar_dir = 1;
        spec->polar_gap_start = -1;              /* gap.start= defaults to gap= */
        skip_ws(p);
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad coord_polar() argument", "");
            int k_start = !strcmp(key, "start"), k_dir = !strcmp(key, "direction"),
                k_gap = !strcmp(key, "gap"), k_in = !strcmp(key, "inner.radius"),
                k_gs = !strcmp(key, "gap.start");
            if (!strcmp(key, "leader")) {
                if (parse_bool(p, &spec->polar_leader))
                    return fail(p, "leader= expects TRUE or FALSE%s", "");
                skip_ws(p);
                if (*p->s == ',') { p->s++; skip_ws(p); }
                continue;
            }
            if (!k_start && !k_dir && !k_gap && !k_in && !k_gs)
                return fail(p, "coord_polar option `%s` not implemented; supported: "
                            "start= (radians), direction= (1 or -1), gap= (degrees "
                            "between group wedges), gap.start= (degrees, the gap at "
                            "start= that holds the ring names), inner.radius= (0..0.9), "
                            "leader= (TRUE: spoke names beside the circle on leader lines)", key);
            skip_ws(p);
            char *end;
            double v = strtod(p->s, &end);
            if (end == p->s) return fail(p, "%s= expects a number", key);
            p->s = end;
            if (k_start) spec->polar_start = v;
            else if (k_dir) {
                if (v != 1 && v != -1) return fail(p, "direction= is 1 (clockwise) or -1", "");
                spec->polar_dir = (int)v;
            } else if (k_gap || k_gs) {
                if (!(v >= 0 && v < 90)) return fail(p, "%s= expects degrees in [0, 90)", key);
                if (k_gap) spec->polar_gap = v; else spec->polar_gap_start = v;
            } else {
                if (!(v >= 0 && v <= 0.9)) return fail(p, "inner.radius= expects 0..0.9", "");
                spec->polar_inner = v;
            }
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "scale_alpha") || !strcmp(name, "scale_alpha_continuous")) {
        /* the opacity range a continuous aes(alpha=) maps onto; ggplot2's
         * default is c(0.1, 1) */
        skip_ws(p);
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad %s() argument", name);
            if (!strcmp(key, "trans") || !strcmp(key, "transform")) {
                /* as the colour scales: opacity by log(value), the legend
                 * at the powers, a value <= 0 not drawn (no log) */
                skip_ws(p);
                char *v = string_lit(p);
                if (!v) return fail(p, "trans= expects a quoted name%s", "");
                if (!strcmp(v, "log10")) spec->alpha_log = 10;
                else if (!strcmp(v, "log2")) spec->alpha_log = 2;
                else if (!strcmp(v, "identity")) spec->alpha_log = 0;
                else { free(v); return fail(p, "scale_alpha(trans=) takes log10, log2 or identity%s", ""); }
                free(v);
                skip_ws(p);
                if (*p->s == ',') { p->s++; skip_ws(p); }
                continue;
            }
            if (strcmp(key, "range"))
                return fail(p, "scale_alpha option `%s` not implemented; supported: "
                            "range=c(lo, hi) (opacities in 0..1), trans=", key);
            skip_ws(p);
            if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
            else return fail(p, "range= expects c(lo, hi)%s", "");
            double a = strtod(p->s, (char **)&p->s);
            skip_ws(p); if (*p->s == ',') p->s++;
            double b = strtod(p->s, (char **)&p->s);
            skip_ws(p);
            if (*p->s != ')' || !(a >= 0 && a <= 1) || !(b >= 0 && b <= 1))
                return fail(p, "range= expects c(lo, hi), both in 0..1%s", "");
            p->s++;
            spec->alpha_lo = a; spec->alpha_hi = b;
            spec->has_alpha_range = 1;
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "coord_fixed") || !strcmp(name, "coord_equal")) {
        /* a fixed aspect: ratio= (or a bare first number) is y units per x
         * unit, default 1; expand=FALSE as coord_cartesian() */
        spec->coord_ratio = 1;
        skip_ws(p);
        int first = 1;
        while (*p->s != ')') {
            const char *save = p->s;
            char *key = NULL;
            if (!(first && (isdigit((unsigned char)*p->s) || *p->s == '.'))) {
                key = ident(p);
                if (!key || expect(p, '=')) { p->s = save;
                    return fail(p, "bad %s() argument", name); }
            }
            first = 0;
            if (key && !strcmp(key, "expand")) {
                int b;
                if (parse_bool(p, &b) || b)
                    return fail(p, "%s() supports only expand=FALSE", name);
                spec->x_exp_mult = spec->x_exp_add = 0; spec->has_x_expand = 1;
                spec->y_exp_mult = spec->y_exp_add = 0; spec->has_y_expand = 1;
            } else if (!key || !strcmp(key, "ratio")) {
                skip_ws(p);
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0) || !isfinite(v))
                    return fail(p, "ratio= expects a positive number%s", "");
                p->s = end;
                spec->coord_ratio = v;
            } else
                return fail(p, "coord_fixed option `%s` not implemented; supported: "
                            "ratio= (y units per x unit, default 1), expand=FALSE "
                            "(xlim()/ylim() set the limits)", key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "coord_flip")) {          /* swap the x and y axes */
        spec->coord_flip = 1;
        return expect(p, ')');
    }
    if (!strcmp(name, "geom_hilight") || !strcmp(name, "geom_highlight")
        || !strcmp(name, "geom_cladelab")) {
        /* ggtree's clade layers: a table keyed (first column) on node id or
         * name, like the other tree joins */
        int hl = name[5] == 'h';
        skip_ws(p);
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '='))
                return fail(p, "%s() takes key=value arguments", name);
            skip_ws(p);
            if (!strcmp(key, "data")) {
                char *v = string_lit(p);
                if (!v) return fail(p, "data= expects a quoted path%s", "");
                if (hl) spec->tree_hl_data = v; else spec->tree_cl_data = v;
            } else if (!strcmp(key, "fill")) {
                char *v = ident(p);
                if (!v) return fail(p, "fill= expects a column name%s", "");
                if (hl) spec->tree_hl_col = v; else spec->tree_cl_fill = v;
            } else if (hl && !strcmp(key, "alpha")) {
                char *end; double v = strtod(p->s, &end);
                if (end == p->s || !(v >= 0 && v <= 1))
                    return fail(p, "alpha= expects a number in [0, 1]%s", "");
                p->s = end; spec->tree_hl_alpha = v;
            } else if (hl && !strcmp(key, "extend")) {
                /* ggtree's extend=: how far past the clade's own deepest tip
                 * the shade runs, here in mm */
                char *end; double v = strtod(p->s, &end);
                if (end == p->s || !(v >= 0)) return fail(p, "extend= expects mm >= 0%s", "");
                p->s = end; spec->tree_hl_extend = v; spec->has_hl_extend = 1;
            } else if (!hl && !strcmp(key, "size")) {
                /* the box title's size in pt, independent of --font-size; the
                 * second line stays 0.8 of it */
                char *end; double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0 && v <= 72))
                    return fail(p, "geom_cladelab(): size= expects pt in (0, 72]%s", "");
                p->s = end; spec->tree_cl_size = v;
            } else if (!hl && (!strcmp(key, "label") || !strcmp(key, "sublabel"))) {
                char *v = ident(p);
                if (!v) return fail(p, "%s= expects a column name", key);
                if (key[0] == 'l') spec->tree_cl_label = v; else spec->tree_cl_sublabel = v;
            } else {
                char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "%s() option `%s` not implemented; supported: %s",
                         name, key, hl ? "data=, fill=, alpha=, extend=" : "data=, label=, sublabel=, fill=, size=");
                free(key);
                return fail(p, "%s", msg);
            }
            free(key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        if (hl && (!spec->tree_hl_data || !spec->tree_hl_col))
            return fail(p, "geom_hilight() needs data= (key column first: node id or "
                        "name) and fill=<column>%s", "");
        if (!hl && (!spec->tree_cl_data || !spec->tree_cl_label))
            return fail(p, "geom_cladelab() needs data= (key column first: node id or "
                        "name) and label=<column>%s", "");
        return expect(p, ')');
    }
    if (!strcmp(name, "geom_tree") || !strcmp(name, "geom_tiplab")
        || !strcmp(name, "geom_nodelab") || !strcmp(name, "geom_nodepoint")
        || !strcmp(name, "geom_tippoint")) {
        char **jdata = NULL, **jcol = NULL;
        if (!strcmp(name, "geom_tree")) spec->tree_mode = 1;
        else if (!strcmp(name, "geom_tiplab")) {
            spec->tree_tiplab = 1;
            jdata = &spec->tree_tl_data; jcol = &spec->tree_tl_col;
        } else if (!strcmp(name, "geom_nodepoint")) {
            spec->tree_nodepoint = 1;
            jdata = &spec->tree_np_data; jcol = &spec->tree_np_col;
        } else if (!strcmp(name, "geom_tippoint")) {
            spec->tree_tippoint = 1;
            jdata = &spec->tree_tp_data; jcol = &spec->tree_tp_col;
        } else spec->tree_nodelab = 1;
        skip_ws(p);
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '='))
                return fail(p, "%s() takes key=value arguments", name);
            skip_ws(p);
            if (!strcmp(key, "layout")) {
                char *v = string_lit(p);
                if (!v) v = ident(p);
                if (!v) return fail(p, "layout= expects rectangular, slanted "
                                    "or circular", "");
                if (!strcmp(v, "rectangular")) spec->tree_layout = 0;
                else if (!strcmp(v, "slanted")) spec->tree_layout = 1;
                else if (!strcmp(v, "circular") || !strcmp(v, "fan"))
                    spec->tree_layout = 2;
                else return fail(p, "layout=%s invalid; use rectangular, slanted "
                                 "or circular", v);
            } else if (!strcmp(key, "label")) {
                char *v = string_lit(p);
                if (!v) v = ident(p);
                if (!v || strcmp(v, "id"))
                    return fail(p, "label= expects id (the node number)", "");
                spec->tree_lab_id = 1;
            } else if (!strcmp(key, "data")) {
                if (!jdata) return fail(p, "%s() takes no data=", name);
                if (!(*jdata = string_lit(p)))
                    return fail(p, "data= expects a quoted path", "");
            } else if ((!strcmp(key, "colour") || !strcmp(key, "color"))
                       && !strcmp(name, "geom_tree")) {
                /* ggtree(colour=NA): the clade sectors carry the picture */
                char *v = is_quote(p) ? string_lit(p) : ident(p);
                if (!v || (strcmp(v, "NA") && strcmp(v, "none")))
                    return fail(p, "geom_tree(colour=) takes NA (hide the branches)%s", "");
                spec->tree_hide_branches = 1;
            } else if ((!strcmp(key, "linewidth") || !strcmp(key, "size"))
                       && !strcmp(name, "geom_tree")) {
                /* ggtree's size= / linewidth=: the branch stroke, ggplot units */
                char *end; double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0)) return fail(p, "linewidth= expects a number > 0%s", "");
                p->s = end; spec->tree_lw = v;
            } else if (!strcmp(key, "size") && (jdata == &spec->tree_np_data
                                                || jdata == &spec->tree_tp_data)) {
                char *end; double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0)) return fail(p, "size= expects a number > 0%s", "");
                p->s = end; spec->tree_pt_size = v;
            } else if (!strcmp(key, "colour") || !strcmp(key, "color")) {
                if (!jcol) return fail(p, "%s() takes no colour=", name);
                if (!(*jcol = ident(p)))
                    return fail(p, "colour= expects a column name", "");
            } else return fail(p, "tree geom option `%s` not implemented; "
                               "supported: layout=, data=, colour=, label=, linewidth= "
                               "on geom_tree(), and size= on the point geoms", key);
            free(key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "scale_x_discrete") || !strcmp(name, "scale_y_discrete")) {
        int isx = name[6] == 'x';
        skip_ws(p);
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '='))
                return fail(p, "%s() supports angle=", name);
            if (!strcmp(key, "expand")) {
                free(key);
                skip_ws(p);
                if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
                else return fail(p, "expand= expects c(mult, add)", "");
                double m2 = strtod(p->s, (char **)&p->s);
                skip_ws(p); if (*p->s == ',') p->s++;
                double a2 = strtod(p->s, (char **)&p->s);
                if (!isfinite(m2) || !isfinite(a2)) return fail(p, "expand= must be finite numbers", "");
                skip_ws(p); if (*p->s == ')') p->s++;
                if (m2 < 0 || a2 < 0)
                    return fail(p, "expand= values must be >= 0", "");
                if (isx) { spec->x_exp_mult = m2; spec->x_exp_add = a2; spec->has_x_expand = 1; }
                else     { spec->y_exp_mult = m2; spec->y_exp_add = a2; spec->has_y_expand = 1; }
            } else if (!strcmp(key, "angle")) {
                free(key);
                skip_ws(p);
                double v = strtod(p->s, (char **)&p->s);
                if (!(v >= 0 && v <= 90))
                    return fail(p, "angle= must be between 0 and 90", "");
                if (isx) spec->x_angle = v; else spec->y_angle = v;
            } else if (!strcmp(key, "limits")) {
                free(key);
                if (isx ? parse_levels(p, &spec->x_limits, &spec->n_x_limits)
                        : parse_levels(p, &spec->y_limits, &spec->n_y_limits)) return -1;
                if (!(isx ? spec->n_x_limits : spec->n_y_limits))
                    return fail(p, "limits= expects c(\"a\", \"b\", ...)", "");
            } else if (isx && (!strcmp(key, "breaks") || !strcmp(key, "labels"))) {
                int isb = key[0] == 'b';
                free(key);
                char **nm, **vv; int nn;
                if (parse_named_strs(p, &nm, &vv, &nn, isb ? "breaks" : "labels")) return -1;
                if (isb) { spec->xd_breaks = vv; spec->n_xd_breaks = nn; }
                else { spec->xd_labels = vv; spec->xd_label_names = nm; spec->n_xd_labels = nn; }
            } else
                return fail(p, "scale_*_discrete() option `%s` not implemented; "
                            "supported: angle=, expand=, limits=, and on x breaks=, labels= "
                            "(the coord_polar() ring plot's spoke names)", key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "facet_wrap")) {
        skip_ws(p);
        if (*p->s != '~') return fail(p, "facet_wrap() expects a formula: facet_wrap(~var)", "");
        p->s++;
        spec->facet_var = colname(p);
        if (!spec->facet_var) return *p->err ? -1 : fail(p, "expected a column name after ~", "");
        skip_ws(p);
        if (*p->s == '+' || *p->s == '~')
            return fail(p, "facet_wrap() takes one variable; for two-way facets "
                        "use facet_grid(rowvar ~ colvar)", "");
        skip_ws(p);
        while (*p->s == ',') {   /* levels=c(...) panel order, scales= free axes */
            p->s++;
            char *key = ident(p);
            if (!key || expect(p, '='))
                return fail(p, "facet_wrap() supports levels=c(...) and scales=", "");
            if (!strcmp(key, "levels")) {
                if (parse_levels(p, &spec->facet_levels, &spec->n_facet_levels)) return -1;
            } else if (!strcmp(key, "ncol") || !strcmp(key, "nrow")) {
                skip_ws(p);
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || v < 1 || v != (int)v)
                    return fail(p, "%s= expects a positive whole number", key);
                p->s = end;
                if (key[1] == 'c') spec->facet_ncol = (int)v;
                else spec->facet_nrow = (int)v;
            } else if (!strcmp(key, "scales")) {
                /* one value, or c("free", "free_colour") to free the axes AND
                 * the colour scale together */
                skip_ws(p);
                int list = p->s[0] == 'c' && p->s[1] == '(';
                if (list) p->s += 2;
                int fx = 0, fy = 0, fc = 0;
                for (;;) {
                    skip_ws(p);
                    char *v = string_lit(p);
                    if (!v) v = ident(p);          /* scales=free reads as well as "free" */
                    if (!v) return fail(p, "scales= expects fixed, free_x, free_y, free, "
                                        "free_colour, or c(...) of them", "");
                    if (!strcmp(v, "fixed")) ;
                    else if (!strcmp(v, "free_x")) fx = 1;
                    else if (!strcmp(v, "free_y")) fy = 1;
                    else if (!strcmp(v, "free"))   { fx = 1; fy = 1; }
                    /* each facet builds its own colour scale and legend block
                     * — one figure, several colour meanings (no ggplot2
                     * equivalent; patchwork territory) */
                    else if (!strcmp(v, "free_colour") || !strcmp(v, "free_color")) fc = 1;
                    else return fail(p, "scales=%s invalid; use fixed, free_x, "
                                     "free_y, free, or free_colour", v);
                    free(v);
                    skip_ws(p);
                    if (!list) break;
                    if (*p->s == ',') { p->s++; continue; }
                    if (*p->s == ')') { p->s++; break; }
                    return fail(p, "expected , or ) in scales=c(...)%s", "");
                }
                spec->free_x = fx; spec->free_y = fy; spec->free_colour = fc;
            } else if (!strcmp(key, "space")) {
                if (parse_space(p, spec)) { free(key); return -1; }
            } else return fail(p, "facet_wrap() option `%s` not implemented; "
                               "supported: levels=c(...), scales=, space=, ncol=, nrow=", key);
            free(key);
            skip_ws(p);
        }
        return expect(p, ')');
    }
    /* facet_grid(rowvar ~ colvar) -- the two-way grid. One panel per (row,
     * col) combination, including the combinations the data never uses, which
     * is the whole point of asking for a grid rather than a wrap. Either side
     * may be `.`, as in ggplot2, for a one-row or one-column grid. */
    if (!strcmp(name, "facet_grid")) {
        const char *form = "facet_grid() expects a two-sided formula: "
                           "facet_grid(rowvar ~ colvar), facet_grid(. ~ colvar) "
                           "or facet_grid(rowvar ~ .)";
        skip_ws(p);
        if (*p->s == '~') return fail(p, form, "");
        char *rv = grid_side(p, &spec->facet_row_levels, &spec->n_facet_row_levels);
        if (!rv) return *p->err ? -1 : fail(p, form, "");
        skip_ws(p);
        if (*p->s == '+') return fail(p, "facet_grid() takes one variable per "
                                      "side; rowvar + rowvar2 ~ colvar is not "
                                      "implemented", "");
        if (expect(p, '~')) return fail(p, form, "");
        char *cv = grid_side(p, &spec->facet_col_levels, &spec->n_facet_col_levels);
        if (!cv) return *p->err ? -1 : fail(p, form, "");
        skip_ws(p);
        if (*p->s == '+') return fail(p, "facet_grid() takes one variable per "
                                      "side; rowvar ~ colvar + colvar2 is not "
                                      "implemented", "");
        if (!strcmp(rv, ".")) { free(rv); rv = NULL; }
        if (!strcmp(cv, ".")) { free(cv); cv = NULL; }
        if (!rv && !cv)
            return fail(p, "facet_grid(. ~ .) names no faceting variable; put a "
                        "column on at least one side", "");
        if (rv && cv && !strcmp(rv, cv))
            return fail(p, "facet_grid() has `%s` on both sides; a grid needs two "
                        "variables (facet_wrap(~var) is the one-way form)", rv);
        spec->facet_grid = 1;
        spec->facet_rowvar = rv;
        spec->facet_colvar = cv;
        skip_ws(p);
        while (*p->s == ',') {
            p->s++;
            char *key = ident(p);
            if (!key || expect(p, '='))
                return fail(p, "facet_grid() supports scales= and space=", "");
            if (!strcmp(key, "scales")) {
                /* per ggplot2's facet_grid: a freed x is shared down a COLUMN
                 * and a freed y across a ROW, not per panel */
                char *v = string_lit(p);
                if (!v) v = ident(p);
                if (!v) { free(key);
                    return fail(p, "scales= expects fixed, free_x, free_y, or free", ""); }
                if (!strcmp(v, "fixed")) { spec->free_x = 0; spec->free_y = 0; }
                else if (!strcmp(v, "free_x")) { spec->free_x = 1; spec->free_y = 0; }
                else if (!strcmp(v, "free_y")) { spec->free_x = 0; spec->free_y = 1; }
                else if (!strcmp(v, "free"))   { spec->free_x = 1; spec->free_y = 1; }
                else if (!strcmp(v, "free_colour") || !strcmp(v, "free_color")) {
                    free(v); free(key);
                    return fail(p, "scales=\"free_colour\" is a facet_wrap() "
                                "extension (one colour scale per panel) and is not "
                                "implemented for facet_grid(); use fixed, free_x, "
                                "free_y or free", "");
                } else { free(key);
                    return fail(p, "scales=%s invalid; use fixed, free_x, free_y, "
                                "or free", v); }
                free(v);
            } else if (!strcmp(key, "space")) {
                if (parse_space(p, spec)) { free(key); return -1; }
            } else if (!strcmp(key, "levels")) {
                free(key);
                return fail(p, "facet_grid() option `levels=` is not implemented; "
                            "order a side in the formula: facet_grid(factor(row, "
                            "levels=c(...)) ~ factor(col, levels=c(...)))", "");
            } else if (!strcmp(key, "ncol") || !strcmp(key, "nrow")) {
                char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "facet_grid() option `%s=` is not "
                         "implemented; the grid shape is the two variables' level "
                         "counts (facet_wrap(~var, %s=) takes it)", key, key);
                free(key);
                return fail(p, "%s", msg);
            } else {
                char msg[CP_ERRLEN];
                snprintf(msg, sizeof msg, "facet_grid() option `%s` not "
                         "implemented; supported: scales=, space=", key);
                free(key);
                return fail(p, "%s", msg);
            }
            free(key);
            skip_ws(p);
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "theme")) {
        /* an arbitrary theme() stays unimplemented (presets only) — except
         * the legend-position pair, which has no preset spelling:
         * theme(legend.position="inside", legend.position.inside=c(x, y))
         * draws the legend block(s) inside the panel(s), where the data
         * leave room. Under scales="free_colour" every facet's block sits
         * at the same (x, y) of its own panel. */
        skip_ws(p);
        while (*p->s != ')') {
            char key[64];
            size_t kl = 0;
            for (;;) {                            /* dotted key, ggplot-style */
                char *seg = ident(p);
                if (!seg) return fail(p, "bad theme() argument", "");
                size_t sl = strlen(seg);
                if (kl + sl + 2 >= sizeof key) return fail(p, "theme() key too long", "");
                memcpy(key + kl, seg, sl); kl += sl; key[kl] = 0;
                free(seg);
                if (*p->s == '.') { key[kl++] = '.'; key[kl] = 0; p->s++; continue; }
                break;
            }
            if (expect(p, '=')) return fail(p, "bad theme() argument", "");
            skip_ws(p);
            if (!strcmp(key, "legend.title.position")) {
                if (parse_title_pos(p, spec, "legend.title.position")) return -1;
            } else if (!strcmp(key, "legend.position")) {
                char *v = word(p);
                if (!v) return fail(p, "theme(legend.position=) expects \"inside\" or \"none\"", "");
                if (!strcmp(v, "none")) {          /* the commonest ggplot2 legend line */
                    free(v);
                    spec->no_legend = spec->no_legend_size = spec->no_legend_shape = 1;
                    spec->no_legend_linetype = spec->no_legend_fill = spec->no_legend_colour = 1;
                    spec->no_legend_alpha = 1;
                    skip_ws(p);
                    if (*p->s == ',') { p->s++; skip_ws(p); }
                    continue;
                }
                if (!strcmp(v, "bottom")) {
                    free(v);
                    spec->legend_bottom = 1; spec->legend_inside = 0;
                    skip_ws(p);
                    if (*p->s == ',') { p->s++; skip_ws(p); }
                    continue;
                }
                if (!strcmp(v, "right")) {         /* the default */
                    free(v);
                    spec->legend_bottom = spec->legend_inside = 0;
                    skip_ws(p);
                    if (*p->s == ',') { p->s++; skip_ws(p); }
                    continue;
                }
                if (strcmp(v, "inside")) {
                    char msg[CP_ERRLEN];
                    snprintf(msg, sizeof msg, "theme(legend.position=\"%s\") is not "
                             "implemented: \"right\" (the default), \"bottom\", "
                             "\"inside\" and \"none\" are; to drop one guide use "
                             "guides(colour=\"none\") or --no-legend", v);
                    return fail(p, "%s", msg);
                }
                free(v);
                spec->legend_inside = 1; spec->legend_bottom = 0;
                if (spec->leg_ix == 0 && spec->leg_iy == 0) {
                    spec->leg_ix = 0.85; spec->leg_iy = 0.15;   /* lower right */
                }
            } else if (!strcmp(key, "aspect.ratio")) {
                /* a bare positive number: panel height / width */
                char *end;
                double v = strtod(p->s, &end);
                if (end == p->s || !(v > 0) || !isfinite(v))
                    return fail(p, "theme(aspect.ratio=) expects a number > 0 (height / width)%s", "");
                p->s = end;
                spec->aspect_ratio = v;
            } else if (!strcmp(key, "legend.position.inside")) {
                if (p->s[0] == 'c' && p->s[1] == '(') p->s += 2;
                else return fail(p, "legend.position.inside= expects c(x, y)", "");
                double x2 = strtod(p->s, (char **)&p->s);
                skip_ws(p); if (*p->s == ',') p->s++;
                double y2 = strtod(p->s, (char **)&p->s);
                if (!isfinite(x2) || !isfinite(y2)) return fail(p, "legend.position.inside= must be finite", "");
                skip_ws(p); if (*p->s == ')') p->s++;
                if (x2 < 0 || x2 > 1 || y2 < 0 || y2 > 1)
                    return fail(p, "legend.position.inside= wants npc "
                                "coordinates in [0, 1]", "");
                spec->leg_ix = x2; spec->leg_iy = y2;
                spec->legend_inside = 1;
            } else if (!strcmp(key, "axis.text.x") || !strcmp(key, "axis.text.y")) {
                /* one axis's labels, as ggplot2 names them by the drawn axis:
                 * .x the bottom, .y the left (also under coord_flip) */
                char *f = ident(p);
                int isx = key[10] == 'x';
                if (f && !strcmp(f, "element_blank")) {
                    free(f);
                    if (expect(p, '(') || expect(p, ')')) return -1;
                    if (isx) spec->axis_text_blank_x = 1; else spec->axis_text_blank_y = 1;
                } else {
                    free(f);
                    return fail(p, "theme(%s=) takes element_blank(); style both axes "
                                "with axis.text=element_text(colour=, size=)", key);
                }
            } else if (!strcmp(key, "axis.text")) {
                /* element_text(colour=) recolours the axis labels -- the ring
                 * plot's spoke, ring and wedge names too; element_blank()
                 * drops them, as theme_void() does */
                char *f = ident(p);
                if (f && !strcmp(f, "element_blank")) {
                    free(f);
                    if (expect(p, '(') || expect(p, ')')) return -1;
                    spec->axis_text_blank = 1; spec->axis_text_show = 0;
                } else if (f && !strcmp(f, "element_text") && !expect(p, '(')) {
                    free(f);
                    spec->axis_text_show = 1; spec->axis_text_blank = 0;   /* ggplot: element_text() draws it */
                    skip_ws(p);
                    while (*p->s != ')') {
                        char *k = ident(p);
                        if (!k || expect(p, '=')) { free(k);
                            return fail(p, "element_text() takes key=value arguments%s", ""); }
                        if (!strcmp(k, "size")) {
                            /* the tick labels: pt, or rel() of base_size */
                            free(k);
                            skip_ws(p);
                            int rel = !strncmp(p->s, "rel(", 4);
                            if (rel) p->s += 4;
                            char *end;
                            double v = strtod(p->s, &end);
                            if (end == p->s || !(v > 0))
                                return fail(p, "element_text(size=) expects a number > 0 or rel(r)%s", "");
                            p->s = end;
                            if (rel && expect(p, ')')) return -1;
                            spec->axis_text_sz = rel ? -v : v;
                            skip_ws(p);
                            if (*p->s == ',') { p->s++; skip_ws(p); }
                            continue;
                        }
                        if (strcmp(k, "colour") && strcmp(k, "color")) {
                            char msg[CP_ERRLEN];
                            snprintf(msg, sizeof msg, "theme(axis.text=element_text(%s=)) is "
                                     "not implemented; colour= and size= are", k);
                            free(k);
                            return fail(p, "%s", msg);
                        }
                        free(k);
                        char *v = string_lit(p);
                        if (!v || parse_color(v, &spec->axis_text_col))
                            return fail(p, "axis.text colour= expects a colour%s", "");
                        spec->has_axis_text_col = 1;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                    }
                    p->s++;
                } else {
                    free(f);
                    return fail(p, "theme(axis.text=) takes element_text(colour=, size=) or "
                                "element_blank()%s", "");
                }
            } else if (!strcmp(key, "strip.text") || !strcmp(key, "strip.text.x")
                       || !strcmp(key, "strip.text.y") || !strcmp(key, "legend.text")
                       || !strcmp(key, "legend.title")
                       || !strcmp(key, "plot.title") || !strcmp(key, "axis.title")) {
                /* element_text(size=N) in pt, or size=rel(r) of base_size;
                 * ggplot's default is rel(0.8). .x is the top strips, .y
                 * facet_grid's row strips. */
                char *f = ident(p);
                if (!f || strcmp(f, "element_text") || expect(p, '(')) {
                    char msg[CP_ERRLEN];
                    snprintf(msg, sizeof msg, "theme(%s=%s()) is not implemented; "
                             "%s=element_text(size=N) is", key, f ? f : "", key);
                    free(f);
                    return fail(p, "%s", msg);
                }
                free(f);
                double v = 0;
                int got = 0, is_strip = strncmp(key, "strip.text", 10) == 0;
                skip_ws(p);
                while (*p->s != ')') {
                    char *k = ident(p);
                    if (!k || expect(p, '=')) { free(k);
                        return fail(p, "element_text() takes key=value arguments%s", ""); }
                    if (is_strip && !strcmp(k, "face")) {
                        /* bold for the strips (and the ring plot's wedge names) */
                        free(k);
                        char *f2 = word(p);
                        if (!f2) return fail(p, "face= expects \"plain\" or \"bold\"%s", "");
                        if (!strcmp(f2, "bold") || !strcmp(f2, "bold.italic")) spec->strip_bold = 1;
                        else if (!strcmp(f2, "plain") || !strcmp(f2, "italic")) spec->strip_bold = 0;
                        else return fail(p, "face=\"%s\" invalid; use plain or bold", f2);
                        got = 1; spec->strip_face_given = 1;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                        continue;
                    }
                    if (is_strip && (!strcmp(k, "colour") || !strcmp(k, "color"))) {
                        free(k);
                        char *c2 = string_lit(p);
                        if (!c2 || parse_color(c2, &spec->strip_col))
                            return fail(p, "strip.text colour= expects a colour%s", "");
                        spec->has_strip_col = 1; got = 1;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                        continue;
                    }
                    if (is_strip && !strcmp(k, "hjust")) {
                        /* ggplot: 0.5 centres the strip label (its default),
                         * 0 puts it at the strip's left edge */
                        free(k);
                        skip_ws(p);
                        char *end;
                        double hj = strtod(p->s, &end);
                        if (end == p->s || hj < 0 || hj > 1)
                            return fail(p, "strip.text hjust= takes 0..1%s", "");
                        p->s = end;
                        spec->strip_hjust = hj; spec->has_strip_hjust = 1; got = 1;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                        continue;
                    }
                    if (!strcmp(key, "plot.title") && !strcmp(k, "hjust")) {
                        /* ggplot: 0 = left (its default), 0.5 = centred */
                        free(k);
                        skip_ws(p);
                        char *end;
                        double hj = strtod(p->s, &end);
                        if (end == p->s || hj < 0 || hj > 1)
                            return fail(p, "plot.title hjust= takes 0..1%s", "");
                        p->s = end;
                        spec->title_hjust = hj; spec->has_title_hjust = 1; got = 1;
                        skip_ws(p);
                        if (*p->s == ',') { p->s++; skip_ws(p); }
                        continue;
                    }
                    if (strcmp(k, "size")) {
                        char msg[CP_ERRLEN];
                        snprintf(msg, sizeof msg, "element_text(%s=) is not implemented "
                                 "for %s; size=%s is", k, key,
                                 is_strip ? " (and face=, colour=, hjust=)"
                                 : !strcmp(key, "plot.title") ? " (and hjust=)" : "");
                        free(k);
                        return fail(p, "%s", msg);
                    }
                    free(k);
                    skip_ws(p);
                    int rel = 0;
                    if (!strncmp(p->s, "rel(", 4)) { rel = 1; p->s += 4; }
                    char *end;
                    v = strtod(p->s, &end);
                    if (end == p->s || !(v > 0))
                        return fail(p, "element_text(size=) expects a number > 0 or rel(r)%s", "");
                    p->s = end;
                    if (rel) { if (expect(p, ')')) return -1; v = -v; }
                    skip_ws(p);
                    if (*p->s == ',') { p->s++; skip_ws(p); }
                }
                p->s++;
                if (v == 0 && !got) return fail(p, "theme(%s=element_text()) needs size=", key);
                if (v == 0) { /* face=/colour= only: sizes stay as they were */ }
                else if (!strcmp(key, "legend.text")) spec->legend_text_sz = v;
                else if (!strcmp(key, "legend.title")) spec->legend_title_sz = v;
                else if (!strcmp(key, "plot.title")) spec->title_sz = v;
                else if (!strcmp(key, "axis.title")) spec->axis_title_sz = v;
                else {
                    if (strcmp(key, "strip.text.y")) spec->strip_x_sz = v;
                    if (strcmp(key, "strip.text.x")) spec->strip_y_sz = v;
                }
            } else if (!strcmp(key, "strip.background")) {
                /* element_blank(): no strip box, the label alone over the
                 * panel (ggplot2's theme(strip.background = element_blank())) */
                char *f = ident(p);
                if (!f || strcmp(f, "element_blank") || expect(p, '(') || expect(p, ')')) {
                    free(f);
                    return fail(p, "theme(strip.background=) takes element_blank()%s", "");
                }
                free(f);
                spec->no_strip_bg = 1;
            } else if (!strcmp(key, "legend.key.size") || !strcmp(key, "legend.key.height")
                       || !strcmp(key, "legend.key.width")
                       || !strcmp(key, "legend.key.spacing.y")
                       || !strcmp(key, "legend.key.spacing")) {
                /* ggplot2's legend key cell and the gap between key rows.
                 * The default key is 17.3 pt whatever base_size says -- as
                 * in ggplot -- so a small-font figure shrinks it here. */
                double v;
                if (parse_unit_pt(p, key, &v)) return -1;
                if (!strcmp(key, "legend.key.size")) spec->key_w = spec->key_h = v;
                else if (!strcmp(key, "legend.key.height")) spec->key_h = v;
                else if (!strcmp(key, "legend.key.width")) spec->key_w = v;
                else { spec->key_gap = v; spec->has_key_gap = 1; }
                if (strncmp(key, "legend.key.spacing", 18) && !(v > 0))
                    return fail(p, "theme(%s=) must be > 0", key);
            } else return fail(p, "theme(%s=) is not implemented; the presets "
                               "(theme_bw() etc., with base_line_size=) cover "
                               "the rest — supported here: legend.position, "
                               "legend.position.inside, legend.key.size, "
                               "legend.key.height, legend.key.width, "
                               "legend.key.spacing.y, legend.text, legend.title, strip.text[.x|.y], strip.background, axis.text[.x|.y], axis.title, plot.title, aspect.ratio", key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strncmp(name, "theme_", 6)) {           /* preset theme selector */
        const char *t = name + 6;
        if      (!strcmp(t, "gray") || !strcmp(t, "grey")) spec->theme = THEME_GRAY;
        else if (!strcmp(t, "bw"))              spec->theme = THEME_BW;
        else if (!strcmp(t, "minimal"))         spec->theme = THEME_MINIMAL;
        else if (!strcmp(t, "classic"))         spec->theme = THEME_CLASSIC;
        else if (!strcmp(t, "void"))            spec->theme = THEME_VOID;
        else if (!strcmp(t, "linedraw"))        spec->theme = THEME_LINEDRAW;
        else if (!strcmp(t, "light"))           spec->theme = THEME_LIGHT;
        else if (!strcmp(t, "dark"))            spec->theme = THEME_DARK;
        else if (!strcmp(t, "few"))             spec->theme = THEME_FEW;
        else return fail(p, "theme `%s()` is not implemented; supported: theme_gray, "
                            "theme_bw, theme_minimal, theme_classic, theme_void, theme_linedraw, "
                            "theme_light, theme_dark, theme_few", name);
        /* optional base_line_size= (ggplot's own theme argument): the width
         * of every chrome line — border, axis line, grid, ticks — as a
         * linewidth value where 0.5 is the ggplot2 default. Data strokes
         * are untouched. */
        skip_ws(p);
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad theme argument", "");
            int is_bls = !strcmp(key, "base_line_size");
            int is_bs  = !strcmp(key, "base_size");
            if (!is_bls && !is_bs)
                return fail(p, "theme option `%s` not implemented "
                            "(base_size=, base_line_size=)", key);
            skip_ws(p);
            char *end;
            double v = strtod(p->s, &end);
            if (end == p->s || !(v > 0) || !isfinite(v))
                return fail(p, is_bs
                            ? "base_size= expects a number > 0 (font size in pt; 11 = the ggplot2 default)"
                            : "base_line_size= expects a number > 0 (0.5 = the ggplot2 default)", "");
            p->s = end;
            if (is_bs) {
                if (v < 1 || v > 100)
                    return fail(p, "base_size= is out of range (expected 1..100 pt)", "");
                spec->base_size = v;
            } else {
                spec->base_line_size = v;
            }
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "ggplot")) {
        /* ggplot(data, aes(...)) -- R's own spelling, accepted as sugar for
         * cinderplot's `data + aes(...)`. The grammar is already ggplot2's; the
         * one thing that does NOT transfer from a model's prior is the
         * invocation shape, so accepting the R form means a caller writing from
         * memory produces something that runs, with no documentation in
         * context. data= and mapping= keywords are honoured too. */
        skip_ws(p);
        while (*p->s != ')') {
            skip_ws(p);
            const char *save = p->s;
            char *key = ident(p);
            skip_ws(p);
            if (key && *p->s == '=') p->s++;
            else { p->s = save; free(key); key = NULL; }
            skip_ws(p);
            int is_aes = !strncmp(p->s, "aes", 3)
                       && (p->s[3] == '(' || isspace((unsigned char)p->s[3]));
            if (is_aes || (key && !strcmp(key, "mapping"))) {
                if (is_aes) p->s += 3;
                if (expect(p, '(')) { free(key); return -1; }
                if (parse_aes(p, spec)) { free(key); return -1; }
            } else {
                char *v = raw_token(p);
                if (!v || !*v) { free(v); free(key);
                    return fail(p, "ggplot() expects a data path", ""); }
                free(spec->data_path);
                spec->data_path = v;
            }
            free(key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; continue; }
            break;
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "ggsave")) {
        /* Accepted and ignored: the output path and size are CLI arguments
         * here, but a spec written from ggplot2 memory tends to end with a
         * ggsave(), and erroring on it would reject an otherwise correct
         * figure over a detail cinderplot has already been told. */
        int depth = 1;
        while (*p->s && depth) {
            if (*p->s == '(') depth++;
            else if (*p->s == ')') depth--;
            else if (*p->s == '"') { char *q = string_lit(p); free(q); continue; }
            if (depth) p->s++;
        }
        return expect(p, ')');
    }
    if (!strcmp(name, "regions")) {
        /* regions("windows.bed") -- several genomic windows on ONE axis, with a
         * physical gap between them. Not a montage and not a grid: the tracks
         * share the axis, so every track maps its own data into the same
         * segmented space and the boundaries line up down the whole stack. */
        char *v = raw_token(p);
        if (!v || !*v) { free(v); return fail(p, "regions() expects a BED path", ""); }
        spec->regions_path = v;
        /* ncol=/nrow= wrap the windows into rows, as facet_wrap() does: each
         * row repeats the whole track stack with its own row names */
        skip_ws(p);
        while (*p->s == ',') {
            p->s++; skip_ws(p);
            char *key = ident(p);
            if (!key || expect(p, '='))
                return fail(p, "bad regions() argument; regions(\"w.bed\"[, ncol=][, nrow=])", "");
            skip_ws(p);
            char *end; double n = strtod(p->s, &end);
            if (!strcmp(key, "ncol") || !strcmp(key, "nrow")) {
                if (end == p->s || n < 1 || n != (int)n)
                    return fail(p, "regions(%s=) expects a whole number >= 1", key);
                p->s = end;
                if (key[0] == 'n' && key[1] == 'c') spec->regions_ncol = (int)n;
                else spec->regions_nrow = (int)n;
            } else return fail(p, "option `%s` not implemented on regions(); "
                               "supported: ncol=, nrow=", key);
            skip_ws(p);
        }
        if (spec->regions_ncol && spec->regions_nrow)
            return fail(p, "regions(): give ncol= or nrow=, not both", "");
        return expect(p, ')');
    }
    if (!strcmp(name, "guides")) {
        /* guides(colour="none", fill="none") -- ggplot2's spelling for dropping
         * a legend. Only "none" is meaningful here: cinderplot has no guide
         * customization to select, so any other value is an error rather than a
         * silently ignored argument. */
        skip_ws(p);
        if (*p->s == ')') return fail(p, "guides() needs an argument, e.g. "
                                         "guides(colour=\"none\")", "");
        while (*p->s != ')') {
            char *key = ident(p);
            if (!key || expect(p, '=')) return fail(p, "bad guides() argument", "");
            /* each aesthetic has its own guide; "none" on one used to drop
             * them all, and guide_legend() options only reach the colour one */
            int is_col = !strcmp(key, "colour") || !strcmp(key, "color") || !strcmp(key, "fill");
            int is_size = !strcmp(key, "size"), is_shape = !strcmp(key, "shape");
            int is_lt = !strcmp(key, "linetype"), is_alpha = !strcmp(key, "alpha");
            if (!is_col && !is_size && !is_shape && !is_lt && !is_alpha) {
                fail(p, "guides() supports colour=, color=, fill=, size=, shape=, linetype=, alpha=", "");
                free(key); return -1;
            }
            skip_ws(p);
            char *v = word(p);                       /* "none" / guide_legend */
            if (!v) { free(key); return fail(p, "guides() values must be \"none\" or guide_legend(...)", ""); }
            if (!strcmp(v, "guide_colourbar") || !strcmp(v, "guide_colorbar")) {
                /* guide_colourbar(direction=, barwidth=, barheight=): the
                 * continuous colour bar's orientation and size. Sizes are
                 * ggplot's: a bare number is in lines (14.4 pt), else
                 * unit(n, "pt"|"mm"|...). */
                free(v);
                if (!is_col) { free(key);
                    return fail(p, "guide_colourbar() applies to colour/fill only%s", ""); }
                skip_ws(p);
                if (*p->s != '(') { free(key); return fail(p, "guide_colourbar expects (...)%s", ""); }
                p->s++;
                skip_ws(p);
                while (*p->s != ')') {
                    char *gk = ident(p);
                    if (!gk || expect(p, '=')) { free(key); free(gk);
                        return fail(p, "bad guide_colourbar() argument%s", ""); }
                    skip_ws(p);
                    if (!strcmp(gk, "direction")) {
                        char *d = string_lit(p);
                        if (!d || (strcmp(d, "horizontal") && strcmp(d, "vertical"))) {
                            free(d); free(gk); free(key);
                            return fail(p, "direction= expects \"horizontal\" or \"vertical\"%s", "");
                        }
                        spec->cbar_horiz = d[0] == 'h';
                        free(d);
                    } else if (!strcmp(gk, "barwidth") || !strcmp(gk, "barheight")) {
                        double v2;
                        if (!strncmp(p->s, "unit", 4)) {
                            if (parse_unit_pt(p, gk, &v2)) { free(gk); free(key); return -1; }
                        } else {
                            char *end;
                            v2 = strtod(p->s, &end);
                            if (end == p->s) { free(gk); free(key);
                                return fail(p, "barwidth=/barheight= expect a number (lines) or unit()%s", ""); }
                            p->s = end;
                            v2 *= 14.4;                  /* lines */
                        }
                        if (!(v2 > 0)) { free(gk); free(key);
                            return fail(p, "barwidth=/barheight= must be > 0%s", ""); }
                        if (gk[3] == 'w') spec->cbar_w = v2; else spec->cbar_h = v2;
                    } else if (!strcmp(gk, "label.theme")) {
                        /* ggplot2's guide_colourbar(label.theme=element_text(
                         * size=)): the bar's tick labels apart from the
                         * discrete keys' legend.text */
                        char *f = ident(p);
                        int bad = !f || strcmp(f, "element_text") || expect(p, '(');
                        free(f);
                        char *sk = bad ? NULL : ident(p);
                        if (bad || !sk || strcmp(sk, "size") || expect(p, '=')) {
                            free(sk); free(gk); free(key);
                            return fail(p, "label.theme= takes element_text(size=N)%s", "");
                        }
                        free(sk);
                        skip_ws(p);
                        char *end;
                        double v2 = strtod(p->s, &end);
                        if (end == p->s || !(v2 > 0)) { free(gk); free(key);
                            return fail(p, "label.theme size= expects a number > 0 (pt)%s", ""); }
                        p->s = end;
                        if (expect(p, ')')) { free(gk); free(key); return -1; }
                        spec->cbar_lab_sz = v2;
                    } else {
                        char msg[CP_ERRLEN];
                        snprintf(msg, sizeof msg, "guide_colourbar option `%s` not "
                                 "implemented (direction=, barwidth=, barheight=, label.theme=)", gk);
                        free(gk); free(key);
                        return fail(p, "%s", msg);
                    }
                    free(gk);
                    skip_ws(p);
                    if (*p->s == ',') { p->s++; skip_ws(p); }
                }
                p->s++;
                free(key);
                skip_ws(p);
                if (*p->s == ',') { p->s++; skip_ws(p); }
                continue;
            }
            if (!strcmp(v, "guide_legend") && !is_col) {
                free(v);
                fail(p, "guides(%s=guide_legend(...)): guide_legend() options apply to "
                        "the colour/fill legend only; \"none\" is the one setting the "
                        "size/shape guides take", key);
                free(key); return -1;
            }
            if (!strcmp(v, "guide_legend")) {
                /* guide_legend(ncol=N) / (nrow=N): fold a long discrete
                 * legend over columns, column-major as in ggplot2. nrow=
                 * caps the rows instead — under scales="free_colour" each
                 * block then derives its own column count, which is what a
                 * 4/6/10-level trio wants. */
                free(v);
                skip_ws(p);
                if (*p->s != '(') return fail(p, "guide_legend expects (ncol=N) or (nrow=N)", "");
                p->s++;
                skip_ws(p);
                while (*p->s != ')') {
                    char *gk = ident(p);
                    if (!gk || expect(p, '=')) return fail(p, "bad guide_legend() argument", "");
                    skip_ws(p);
                    if (!strcmp(gk, "title.position")) {
                        if (parse_title_pos(p, spec, "guide_legend(title.position)")) {
                            free(gk); return -1;
                        }
                    } else if (!strcmp(gk, "reverse")) {
                        if (parse_bool(p, &spec->legend_reverse))
                            return fail(p, "reverse= expects TRUE or FALSE", "");
                    } else if (!strcmp(gk, "ncol") || !strcmp(gk, "nrow")) {
                        char *end;
                        double n2 = strtod(p->s, &end);
                        if (end == p->s || n2 < 1 || n2 != (int)n2)
                            return fail(p, "guide_legend %s= expects a positive integer", gk);
                        p->s = end;
                        if (gk[1] == 'c') spec->legend_ncol = (int)n2;
                        else spec->legend_nrow = (int)n2;
                    } else return fail(p, "guide_legend option `%s` not implemented "
                                     "(ncol=, nrow=, reverse=, title.position=)", gk);
                    skip_ws(p);
                    if (*p->s == ',') { p->s++; skip_ws(p); }
                }
                p->s++;
                if (spec->legend_ncol && spec->legend_nrow)
                    return fail(p, "guide_legend: give ncol= or nrow=, not both", "");
            } else if (!strcmp(v, "none")) {
                free(v);
                if (is_col) {
                    spec->no_legend = 1;
                    if (key[0] == 'f') spec->no_legend_fill = 1;
                    else spec->no_legend_colour = 1;
                }
                else if (is_size) spec->no_legend_size = 1;
                else if (is_alpha) spec->no_legend_alpha = 1;
                else if (is_lt) spec->no_legend_linetype = 1;
                else spec->no_legend_shape = 1;
            } else {
                free(v); free(key);
                return fail(p, "guides() supports \"none\" or guide_legend(ncol=/nrow=/reverse=/title.position=)", "");
            }
            free(key);
            skip_ws(p);
            if (*p->s == ',') { p->s++; skip_ws(p); }
        }
        return expect(p, ')');
    }
    /* a few near-misses get a pointer instead of the whole menu */
    if (!strcmp(name, "geom_path") || !strcmp(name, "geom_step") || !strcmp(name, "geom_area")
        || !strcmp(name, "geom_violin") || !strcmp(name, "geom_crossbar")
        || !strcmp(name, "geom_pointrange") || !strcmp(name, "geom_bin2d")
        || !strcmp(name, "geom_polygon") || !strcmp(name, "geom_dotplot") || !strcmp(name, "geom_rug")
        || !strcmp(name, "geom_freqpoly") || !strcmp(name, "geom_curve") || !strcmp(name, "geom_count"))
        return fail(p, "%s() is not implemented; the geoms are "
                    "geom_point/jitter/line/smooth/col/bar/histogram/boxplot/density/tile/raster/hex/segment/rect/hline/vline/abline/errorbar/linerange/ribbon/density_ridges/text/label/text_repel/label_repel()", name);
    if (!strcmp(name, "scale_colour_gradientn") || !strcmp(name, "scale_color_gradientn")
        || !strcmp(name, "scale_fill_gradientn"))
        return fail(p, "%s() is not implemented; use gradient2() (three stops) or a "
                    "named ramp (viridis, magma, ..., scale_*_distiller(palette=))", name);
    if (!strcmp(name, "theme_set") || !strcmp(name, "library") || !strcmp(name, "print")
        || !strcmp(name, "dev.off") || !strcmp(name, "pdf") || !strcmp(name, "png"))
        return fail(p, "%s() is R session plumbing, not part of a plot; the spec is "
                    "`data + aes() + geom_*()` and the output is the CLI argument", name);
    return fail(p, "`%s()` is not implemented; supported: "
                   "aes(), ggplot(), ggsave(); geom_point/jitter/line/smooth/col/bar/histogram/"
                   "boxplot/density/density_ridges/tile/raster/hex/segment/rect/hline/vline/abline/errorbar/linerange/ribbon/"
                   "text/label/text_repel/label_repel(), annotate(); labs()/xlab()/ylab()/ggtitle(); "
                   "facet_wrap(~var), facet_grid(row ~ col); coord_flip/polar/cartesian/fixed(); scale_x|y_log10/log2/continuous/"
                   "discrete(), xlim(), ylim(), scale_x_genome(); scale_colour|fill_manual/brewer/"
                   "distiller/identity/gradient/gradient2/viridis/magma/...(); theme_bw/minimal/"
                   "classic/...(), theme(legend.position=), guides(); heatmap(), annotation(), "
                   "legend(), dendrogram(), highlight(); region()/regions(), coverage(), interval(), "
                   "genes(), arcs(), matrix(), signal(), cytoband(), ideogram(); geom_tree/tiplab/nodelab/"
                   "tippoint/nodepoint(); chord(); venn(); upset()", name);
}

/* heatmap mode with no legend(): key the first heatmap with a colour bar on
 * its right, as ComplexHeatmap does, titled by its name= (or labs(fill=)).
 * Called once the CLI flags are in, so --no-legend, guides(fill="none") and
 * theme(legend.position="none") leave it off. */
void dsl_auto_heatmap_legend(PlotSpec *spec) {
    if (spec->no_legend || spec->no_legend_fill) return;
    int first = -1;
    for (int i = 0; i < spec->nhobjs; i++) {
        if (spec->hobjs[i].type == HM_LEGEND) return;
        if (spec->hobjs[i].type == HM_HEATMAP && first < 0) first = i;
    }
    if (first < 0 || spec->nhobjs == MAX_HMOBJS) return;
    char *nm = cp_xstrdup(spec->hobjs[first].name);
    int given = spec->hobjs[first].name_given;
    char err[CP_ERRLEN];
    P p = {"", err};
    HMObj *o = hm_new(&p, spec, HM_LEGEND);
    if (!o) { free(nm); return; }
    o->place.kind = PL_RIGHT_OF; o->place.given = 1;
    o->place.anchor = nm;
    if (given && !spec->lab_fill) o->title = cp_xstrdup(nm);
}

int dsl_parse(const char *src, PlotSpec *spec, char *err) {
    { int bad = cp_utf8_bad_byte(src);
      if (bad >= 0) { snprintf(err, CP_ERRLEN, "the spec is not valid UTF-8 (byte 0x%02X)", bad); return -1; } }
    P p = {src, err};
    memset(spec, 0, sizeof *spec);
    /* <0 means "decide from the measured labels"; 0 is a caller asking for
     * horizontal, which is a different thing and must survive. */
    spec->x_angle = spec->y_angle = -1;
    spec->chord_gap = -1;                        /* unset; gap=0 is a real request */
    spec->fill.kind = FILL_VIRIDIS;              /* default heatmap fill */
    /* default theme = THEME_GRAY (enum 0, the memset default) */

    /* leading data term, unless the first term is a function call (track
     * mode starts with region()/coverage() — no top-level data file) */
    skip_ws(&p);
    const char *s = p.s;
    if (*p.s == '"' || *p.s == '\'') {   /* "my data.csv" + ...: a path with spaces */
        spec->data_path = string_lit(&p);
        if (!spec->data_path) return fail(&p, "unterminated quoted data path at start of spec", "");
        if (!*spec->data_path) return fail(&p, "missing data file at start of spec", "");
    } else {
        while (*p.s && *p.s != '+' && !isspace((unsigned char)*p.s)) {
            if (*p.s == '(') break;
            p.s++;
        }
        if (*p.s == '(') {                 /* function-first: no data file */
            p.s = s;
            if (parse_term(&p, spec)) return -1;
        } else {
            spec->data_path = strndup(s, p.s - s);
            if (!*spec->data_path) return fail(&p, "missing data file at start of spec", "");
        }
    }

    for (;;) {
        skip_ws(&p);
        if (!*p.s) break;
        if (expect(&p, '+')) return -1;
        if (parse_term(&p, spec)) return -1;
    }

    int is_hm = spec->nhobjs > 0 && !spec->nlayers && !spec->x.col
              && !spec->facet_var && !spec->facet_grid;
    int is_trk = spec->ntracks > 0;
    /* aes(fill=) is stored in spec->colour (fill and colour are one aesthetic
     * here), but scale_fill_*() writes spec->fill, which only heatmap mode
     * reads. In grammar mode that made every scale_fill_gradient/viridis/jet a
     * silent no-op: the spec parsed, the run succeeded, and the default ramp
     * came out. Alias it onto the colour scale instead. scale_colour_*() still
     * wins if both are given. */
    if (spec->pfill.col && spec->has_cman && spec->has_fman) {
        /* colour= reads the shared arrays: give it its own scale back */
        memcpy(spec->manual_cols, spec->cman_cols, sizeof spec->manual_cols);
        memcpy(spec->manual_names, spec->cman_names, sizeof spec->manual_names);
        spec->n_manual = spec->n_cman; spec->has_manual = 1; spec->manual_fill = 0;
    }
    {
        int lay_fill = 0;
        for (int i = 0; i < spec->nlayers; i++)
            if (spec->layers[i].type == GEOM_TILE
                && (spec->layers[i].fill_col || spec->layers[i].data)) lay_fill = 1;
        if (spec->nfsegs || lay_fill) {
            int tiles_only = spec->nlayers > 0;
            for (int i = 0; i < spec->nlayers; i++)
                if (spec->layers[i].type != GEOM_TILE) tiles_only = 0;
            if (!spec->polar || !tiles_only)
                return fail(&p, "new_scale_fill(), geom_tile(aes(fill=)) and "
                            "geom_tile(data=) are implemented for the coord_polar() "
                            "ring plot so far: tiles only, with coord_polar()%s", "");
            fillseg_snapshot(spec, &spec->fsegs[spec->nfsegs]);   /* the last segment */
        }
    }
    if (!is_hm && !is_trk && spec->has_fill && !spec->has_colour_scale && !spec->pfill.col) {
        spec->colour_scale = spec->fill;
        spec->has_colour_scale = 1;
    }
    /* ... and the mirror image in heatmap mode: scale_colour_gradient2() on a
     * heatmap() parsed and changed nothing, because heatmap.c reads only the
     * fill scale. One aesthetic, so alias the other way there. */
    if (is_hm && spec->has_colour_scale && !spec->has_fill) {
        spec->fill = spec->colour_scale;
        spec->has_fill = 1;
    }
    /* labs(fill=) titles that same aesthetic, so honour it when labs(colour=)
     * was not given. */
    if (!is_hm && !is_trk && !spec->upset_mode && spec->lab_fill && !spec->lab_colour
        && !spec->pfill.col)                     /* upset(): labs(fill=) titles its own key */
        spec->lab_colour = spec->lab_fill;

    /* ---- the range geoms and the ymin alias ----
     * aes(ymin=) used to alias y (the rect-corner spelling). It is its own
     * aesthetic now (geom_errorbar needs y AND ymin distinct); a spec with
     * ymin= and no y= keeps the old meaning -- UNLESS a range geom is present,
     * where ggplot's canonical aes(x, ymin=lo, ymax=hi) + geom_errorbar() has
     * no y at all. Then y takes the same column as ymin: the renderer needs a
     * y for its row filter and range, the rows it would drop (NA ymin) have
     * no bar anyway, and ggplot titles that axis by the first y-family
     * aesthetic, which is ymin. */
    int nrange = 0, nother = 0;
    for (int i = 0; i < spec->nlayers; i++) {
        GeomType t = spec->layers[i].type;
        if (t == GEOM_ERRORBAR || t == GEOM_LINERANGE || t == GEOM_RIBBON) nrange++;
        else if (t != GEOM_HLINE && t != GEOM_VLINE && t != GEOM_ABLINE) nother++;
    }
    if (!spec->y.col && spec->ymin.col) {
        if (nrange && !nother) spec->y = spec->ymin;
        else if (nrange)
            return fail(&p, "geom_errorbar()/geom_linerange()/geom_ribbon() beside another geom "
                        "need aes(y=) for that geom (aes(x, y=mean, ymin=lo, ymax=hi))", "");
        else {
            spec->y = spec->ymin;
            memset(&spec->ymin, 0, sizeof spec->ymin);
        }
    }

    /* aes(fill=) beside aes(colour=) has one reader: a filled point glyph */
    if (spec->pfill.col) {
        int filled = 0;
        for (int i = 0; i < spec->nlayers; i++)
            if ((spec->layers[i].type == GEOM_POINT || spec->layers[i].type == GEOM_JITTER)
                && spec->layers[i].pt_shape >= 21) filled = 1;
        if (!filled)
            return fail(&p, "aes(): colour= and fill= both map the colour aesthetic "
                        "unless a point layer draws a filled glyph -- "
                        "geom_point(shape=21) fills by fill= and outlines by colour= "
                        "(on geom_boxplot the key alone chooses body vs chrome); "
                        "else give one", "");
        if (spec->has_fill && spec->pfill.col && !spec->has_manual)
            return fail(&p, "a continuous scale_fill_*() with a filled point is not "
                        "implemented; fill= is the discrete body colour "
                        "(scale_fill_manual(values=) keys it), colour= takes the "
                        "continuous scale", "");
    }

    /* ---- mode mixing ---- */
    int any_tree = spec->tree_mode || spec->tree_tiplab || spec->tree_nodelab
                || spec->tree_nodepoint || spec->tree_tippoint
                || spec->tree_hl_data || spec->tree_cl_data;
    int any_grammar = spec->nlayers || spec->x.col || spec->facet_var || spec->facet_grid;
    if (spec->venn_mode) {
        if (spec->chord_mode || any_grammar || spec->nhobjs || spec->ntracks || any_tree
            || spec->polar || spec->nannos || spec->coord_flip)
            return fail(&p, "venn() is its own mode and cannot be mixed with "
                        "aes()/geom_*, facet_wrap(), coord_*(), heatmap(), chord(), "
                        "tracks, trees or annotate()", "");
        if (spec->lab_x || spec->lab_y || spec->lab_colour || spec->lab_fill
            || spec->lab_shape || spec->lab_size || spec->lab_linetype || spec->lab_subtitle)
            return fail(&p, "venn() draws no axes or legend; labs(title=, caption=) "
                        "apply (set subtitles come from subtitle=)", "");
        if (spec->has_xlim || spec->has_ylim || spec->log_x || spec->log_y
            || spec->has_colour_scale || spec->has_fill || spec->no_legend
            || spec->legend_inside || spec->n_manual_labs || spec->has_manual)
            return fail(&p, "venn() takes no scales or guides; colours come from "
                        "set_colours= and the colour= column", "");
        return 0;
    }
    if (spec->upset_mode) {
        if (spec->venn_mode || spec->chord_mode || any_grammar || spec->nhobjs || spec->ntracks
            || any_tree || spec->polar || spec->nannos || spec->coord_flip)
            return fail(&p, "upset() is its own mode and cannot be mixed with "
                        "aes()/geom_*, facet_wrap(), coord_*(), heatmap(), venn(), chord(), "
                        "tracks, trees or annotate()", "");
        if (spec->lab_colour || spec->lab_shape || spec->lab_size || spec->lab_linetype
            || spec->lab_subtitle)
            return fail(&p, "upset() takes labs(title=, caption=, y=, fill=); the other "
                        "labels have nothing to name", "");
        if (spec->has_xlim || spec->has_ylim || spec->log_x || spec->log_y
            || spec->has_colour_scale || spec->has_fill)
            return fail(&p, "upset() takes no continuous scales; bar colours come from "
                        "fill= and scale_fill_manual(values=)", "");
        if (spec->has_manual && !spec->up_fill)
            return fail(&p, "scale_fill_manual() colours the bars by upset(fill=); give "
                        "fill= the column to colour by", "");
        return 0;
    }
    if (spec->chord_mode) {
        if (any_grammar || spec->nhobjs || spec->ntracks || any_tree || spec->polar
            || spec->nannos || spec->coord_flip)
            return fail(&p, "chord() is its own mode and cannot be mixed with "
                        "aes()/geom_*, facet_wrap(), coord_*(), heatmap(), tracks, "
                        "trees or annotate()", "");
        if (spec->theme || spec->base_line_size > 0)
            return fail(&p, "theme_*() has no effect on a chord diagram (no panel, "
                        "no axes) and is refused rather than ignored", "");
        if (spec->lab_x || spec->lab_y || spec->lab_colour || spec->lab_fill
            || spec->lab_shape || spec->lab_size || spec->lab_linetype
            || spec->lab_subtitle || spec->lab_caption)
            return fail(&p, "chord() draws no axes or legend; only labs(title=) applies", "");
        if (spec->has_xlim || spec->has_ylim || spec->log_x || spec->log_y
            || spec->has_colour_scale || spec->has_fill || spec->no_legend
            || spec->legend_inside || spec->n_manual_labs)
            return fail(&p, "chord() takes no scales or guides beyond "
                        "scale_*_manual(values=) for the sector colours", "");
        return 0;                                /* chord mode: nothing else to check */
    }
    if (any_tree && (spec->nhobjs || spec->ntracks || any_grammar || spec->polar
                     || spec->nannos || spec->coord_flip || spec->nhls))
        return fail(&p, spec->tree_mode
                    ? "geom_tree() is its own mode and cannot be mixed with aes()/geom_*, "
                      "heatmap(), the track verbs, coord_*() or annotate()"
                    : "the tree geoms (geom_tiplab() etc.) belong to geom_tree() and "
                      "cannot be mixed with aes()/geom_*, heatmap() or the track verbs", "");
    /* highlight() pairs its form with its mode: the ("row","col") cell form
     * is heatmap()'s, the row=/region= and file forms are matrix() track's.
     * A form in the wrong mode renders nothing it could mean, so it errors. */
    for (int i = 0; i < spec->nhls; i++) {
        const CellHighlight *h = &spec->hls[i];
        int trackform = h->file || h->region;
        if (trackform && spec->ntracks == 0)
            return fail(&p, "highlight(row=, region=) and highlight(\"boxes.tsv\") box a "
                        "matrix() track and need track mode; a heatmap() cell is "
                        "highlight(\"row\",\"col\")", "");
        if (!trackform && spec->nhobjs == 0)
            return fail(&p, spec->ntracks
                        ? "highlight(\"row\",\"col\") boxes a heatmap() cell; on a matrix() "
                          "track write highlight(name=, row=, region=\"chr:beg-end\")"
                        : "highlight() marks a heatmap() cell and needs heatmap mode", "");
    }
    if (spec->ntracks > 0 && spec->nhls > 0) {
        int nmat = 0;
        for (int i = 0; i < spec->ntracks; i++) nmat += spec->tobjs[i].type == TRK_MATRIX;
        if (nmat == 0)
            return fail(&p, "highlight() on the track browser boxes a matrix() track; "
                        "there is none in this spec", "");
    }
    if (spec->polar && spec->coord_flip)
        return fail(&p, "coord_polar() and coord_flip() contradict each other", "");
    for (int i = 0; i < spec->nlayers; i++)
        if (spec->layers[i].hex && spec->polar)
            return fail(&p, "geom_hex() draws on Cartesian axes; coord_polar() rings "
                        "are geom_tile()%s", "");
    if ((spec->fill.log_base || spec->colour_scale.log_base) && (spec->nhobjs || spec->ntracks))
        return fail(&p, "trans= on a colour scale is implemented for grammar plots; heatmap "
                    "and track modes map the value linearly%s", "");
    if (spec->araster && (spec->polar || spec->coord_flip))
        return fail(&p, "annotation_raster() draws on Cartesian x/y; not under %s",
                    spec->polar ? "coord_polar()" : "coord_flip()");
    if (spec->araster && (spec->nhobjs || spec->ntracks))
        return fail(&p, "annotation_raster() sits under a grammar plot's layers%s", "");
    if ((spec->rev_x || spec->rev_y) && spec->polar)
        return fail(&p, "scale_*_reverse() is not implemented under coord_polar()%s", "");
    if ((spec->rev_x || spec->rev_y) && (spec->nhobjs || spec->ntracks))
        return fail(&p, "scale_*_reverse() reverses a grammar plot's axis; heatmap and "
                    "track modes have their own layout%s", "");
    if (spec->coord_ratio > 0 && (spec->polar || spec->coord_flip))
        return fail(&p, "coord_fixed() is a coordinate system of its own; it does "
                    "not combine with %s", spec->polar ? "coord_polar()" : "coord_flip()");
    if (spec->coord_ratio > 0 && (spec->free_x || spec->free_y))
        return fail(&p, "coord_fixed() needs one data range for every panel; "
                    "facet scales=\"free\" gives each panel its own (as in ggplot2)%s", "");
    /* angle= leans the BOTTOM axis's labels; on the side axis it was parsed
     * and dropped. Under coord_flip() the bottom axis is y. */
    if (spec->coord_flip ? spec->x_angle >= 0 : spec->y_angle >= 0)
        return fail(&p, "angle= tilts the bottom axis's tick labels; that is %s here",
                    spec->coord_flip ? "scale_y_*(angle=) under coord_flip()"
                                     : "scale_x_*(angle=)");
    if (spec->nannos > 0 && !any_grammar)
        return fail(&p, "annotate() places a mark on a grammar panel and needs "
                    "aes()/geom_*", "");

    if (spec->ntracks > 0) {           /* track (locus-browser) mode */
        int nmat = 0, nleg = 0;
        for (int i = 0; i < spec->ntracks; i++) nmat += spec->tobjs[i].type == TRK_MATRIX;
        /* legend() is the one heatmap-mode object the browser takes: it keys
         * the matrix() track and sits in the right margin, so the anchor
         * placements and the anchor name mean nothing here and are refused
         * rather than dropped. */
        for (int i = 0; i < spec->nhobjs; i++) {
            const HMObj *o = &spec->hobjs[i];
            if (o->type != HM_LEGEND) break;
            nleg++;
            if (nmat == 0)
                return fail(&p, "legend() on the track browser keys a matrix() track, and "
                            "there is none in this spec", "");
            if (o->place.given)
                return fail(&p, "legend() on the track browser sits in the right margin "
                            "beside the matrix() track; placements (right_of/left_of/"
                            "top_of/beneath) are heatmap-mode", "");
            if (o->name_given)
                return fail(&p, "legend(name=) names an anchor for heatmap-mode placements; "
                            "the track legend has none (title= names the key)", "");
            if (nleg > 1)
                return fail(&p, "one legend() per track figure: it describes the "
                            "matrix() track", "");
        }
        if (any_grammar || spec->nhobjs > nleg)
            return fail(&p, "track functions cannot be mixed with grammar/heatmap", "");
        if (spec->polar || spec->coord_flip || spec->coord_ratio > 0)
            return fail(&p, "coord_polar()/coord_flip()/coord_fixed() do not apply to the track browser", "");
        if (spec->aspect_ratio > 0)
            return fail(&p, "theme(aspect.ratio=) does not apply to the track browser%s", "");
        /* the preset itself (panel, grid, strips) has nothing to act on here,
         * but base_line_size= does: it scales the track frames and ticks
         * through cp_line_scale, so theme_*(base_line_size=) is honoured */
        if (spec->theme && !(spec->base_line_size > 0) && !(spec->base_size > 0))
            return fail(&p, "theme_*() presets have no effect on the track browser; "
                        "only theme_*(base_line_size=) (frame and tick width) and "
                        "base_size= (label size) apply", "");
        return 0;
    }

    if (spec->nhobjs > 0 && any_grammar) {
        /* Grammar mode + annotation(): a categorical metadata band under the
         * panel, keyed by x category, with its own palette and legend. Only
         * annotation() crosses this line — heatmap()/legend()/dendrogram()
         * stay heatmap-mode verbs. */
        for (int i = 0; i < spec->nhobjs; i++) {
            const HMObj *o = &spec->hobjs[i];
            if (o->type != HM_ANNOTATION)
                /* legend() is a heatmap-mode primitive, but the supported-verbs
                 * list advertises it, so someone reaching for it to control a
                 * grammar legend lands here. Say so, and point at what they
                 * actually want. */
                return fail(&p, o->type == HM_LEGEND
                            ? "legend() places a legend beside a heatmap() and cannot be "
                              "used with aes()/geom_*; in grammar mode the legend is "
                              "automatic — suppress it with guides(colour=\"none\")"
                            : "heatmap() cannot be mixed with aes()/geom_*/facet_wrap()/facet_grid()", "");
            if (o->place.given)
                return fail(&p, "annotation() under a grammar panel always draws "
                            "beneath it; placements (left_of/right_of/...) are "
                            "heatmap-mode", "");
            /* a 2nd+ band inherits hm_new's TOP_OF default (a heatmap-mode
             * convention); under a grammar panel every band is a full-width
             * strip, so normalise before render.c looks */
            ((HMObj *)o)->place.kind = PL_FULL;
            if (!o->gr_axis_y && (o->gr_side == 1 || o->gr_side == 2))
                return fail(&p, "annotation(side=left/right) belongs to a y band; add "
                            "axis=\"y\" (an x band always draws beneath the panel)", "");
            if (o->gr_axis_y && o->gr_side == 3)
                return fail(&p, "annotation(axis=\"y\") draws beside the panel: "
                            "side=\"left\" (default) or \"right\"", "");
            if (!o->data)
                return fail(&p, "annotation() needs a data file: "
                            "annotation(\"meta.tsv\"[, column=\"...\"])", "");
        }
        /* falls through to the grammar-mode checks below */
    } else if (spec->nhobjs > 0) {               /* matrix mode */
        /* scale_*_manual() used to be refused outright here, because the cells
         * were always mapped through a continuous FillScale. They no longer
         * are: a categorical matrix takes the manual palette. Whether THIS
         * matrix is categorical is only known once its file is read, so the
         * pairing check (manual vs numbers, a ramp vs categories) lives in
         * heatmap.c beside the data, and still errors rather than ignoring. */
        if (spec->hobjs[0].type != HM_HEATMAP)
            return fail(&p, "the first placed object must be a heatmap()", "");
        /* show.legend=FALSE passes: beside a heatmap() a band is keyed only
         * by a legend() that names it, so it already has no key (a script
         * writing it for every band, as on a grammar plot, still runs) */
        for (int i = 0; i < spec->nhobjs; i++)
            if (spec->hobjs[i].gr_axis_given || spec->hobjs[i].gr_side)
                return fail(&p, "annotation(axis=, side=) belong to a band on a grammar "
                            "plot's x or y; beside a heatmap() use placements "
                            "(left_of(), beneath(), ...)", "");
        for (int i = 0; i < spec->nhobjs; i++)
            if (spec->hobjs[i].type == HM_LEGEND
                && (spec->hobjs[i].missing || spec->hobjs[i].missing_off))
                return fail(&p, "legend(missing=) labels the background swatch a matrix() "
                            "track's key adds; a heatmap() key draws no NA swatch", "");
        if (spec->aspect_ratio > 0)
            return fail(&p, "theme(aspect.ratio=) does not apply to heatmap mode; heatmap(aspect=) "
                        "sets the cell shape%s", "");
        if (spec->polar || spec->coord_flip || spec->coord_ratio > 0)
            return fail(&p, "coord_polar()/coord_flip()/coord_fixed() do not apply to heatmap mode "
                        "(cluster=diagonal/symmetric and placements set the layout)", "");
        /* as for tracks: the preset is inert (box=/grid= frame the cells) but
         * base_line_size= scales the frames through cp_line_scale */
        if (spec->theme && !(spec->base_line_size > 0) && !(spec->base_size > 0))
            return fail(&p, "theme_*() presets have no effect in heatmap mode (box=/grid= "
                        "frame the cells); only theme_*(base_line_size=) and "
                        "base_size= (label size) apply", "");
        return 0;
    }
    if (spec->n_manual_labs)
        /* the two discrete keys that honour it are heatmap and track mode,
         * both returned above; the grammar-mode legend prints the factor's
         * levels and would drop the renames silently */
        return fail(&p, "scale_*_manual(labels=) renames the levels of a heatmap() or "
                    "matrix() track key; the grammar-mode legend does not take it -- "
                    "rename the levels in the data", "");
    if (spec->tree_mode) {          /* tree mode: the topology is the data */
        if (spec->base_line_size > 0)
            return fail(&p, "theme_*(base_line_size=) has no effect on a tree (no panel "
                        "chrome) and is refused rather than ignored; base_size= sets label size", "");
        if (spec->theme && !(spec->base_size > 0))
            return fail(&p, "theme_*() has no effect on a tree (no panel chrome) and "
                        "is refused rather than ignored; only base_size= applies (label size)", "");
        return 0;
    }
    if (any_tree)
        return fail(&p, "the tree geoms need a geom_tree()", "");
    for (int i = 0; i < spec->nlayers; i++)
        if (spec->layers[i].type == GEOM_SMOOTH && !spec->layers[i].se_given)
            return fail(&p, "geom_smooth() defaults to se=TRUE in ggplot2 and the "
                        "confidence ribbon is not implemented here; say se=FALSE "
                        "to ask for the fitted line alone", "");
    if (spec->nlayers == 0)
        return fail(&p, "no geom given; add e.g. + geom_point()", "");
    int nstat = 0, nref = 0;   /* stats compute y; reference lines are overlays */
    for (int i = 0; i < spec->nlayers; i++) {
        GeomType t = spec->layers[i].type;
        if (t == GEOM_HISTOGRAM || t == GEOM_BAR || t == GEOM_DENSITY) nstat++;
        else if (t == GEOM_HLINE || t == GEOM_VLINE || t == GEOM_ABLINE) nref++;
    }
    if (nstat && spec->nlayers - nstat - nref > 0)
        return fail(&p, "geom_histogram()/geom_bar()/geom_density() cannot be combined with other data geoms yet", "");
    if (!spec->x.col)
        return fail(&p, "aes() must map x", "");
    if (nstat && spec->y.col)
        return fail(&p, "geom_histogram()/geom_bar()/geom_density() compute y; do not map y", "");
    if (!nstat && !spec->y.col)
        return fail(&p, nrange ? "geom_errorbar()/geom_linerange() need aes(ymin=, ymax=)"
                    : "aes() must map y", "");
    for (int i = 0; i < spec->nlayers; i++)
        if ((spec->layers[i].type == GEOM_TEXT || spec->layers[i].type == GEOM_LABEL)
            && !spec->label.col)
            return fail(&p, "geom_text()/geom_label() need aes(label=...)", "");

    /* fill= and colour= are one aesthetic here, so on a geom that only
     * strokes (points, lines) fill= paints the stroke, and on one that only
     * fills (bars, tiles) colour= paints the fill. ggplot2 would draw the
     * other thing (a hollow point, an outline). Say so on stderr rather
     * than reinterpret silently; the figure is still what a reader expects. */
    if (spec->colour.col && spec->nlayers - nref > 0) {
        int stroke = 0, area = 0;
        for (int i = 0; i < spec->nlayers; i++) {
            GeomType t = spec->layers[i].type;
            if (t == GEOM_POINT || t == GEOM_JITTER || t == GEOM_LINE || t == GEOM_SMOOTH
                || t == GEOM_TEXT || t == GEOM_LABEL || t == GEOM_SEGMENT
                || t == GEOM_ERRORBAR || t == GEOM_LINERANGE) stroke++;
            else if (t == GEOM_COL || t == GEOM_BAR || t == GEOM_HISTOGRAM
                     || t == GEOM_TILE || t == GEOM_RECT || t == GEOM_RIBBON
                     || t == GEOM_RIDGES) area++;
        }
        const char *g0 = NULL;
        for (int i = 0; i < spec->nlayers && !g0; i++) {
            GeomType t = spec->layers[i].type;
            if (t == GEOM_HLINE || t == GEOM_VLINE || t == GEOM_ABLINE || t == GEOM_BOXPLOT) continue;
            g0 = t == GEOM_POINT ? "geom_point" : t == GEOM_JITTER ? "geom_jitter"
               : t == GEOM_LINE ? "geom_line" : t == GEOM_SMOOTH ? "geom_smooth"
               : t == GEOM_TEXT ? "geom_text" : t == GEOM_LABEL ? "geom_label"
               : t == GEOM_SEGMENT ? "geom_segment" : t == GEOM_ERRORBAR ? "geom_errorbar"
               : t == GEOM_LINERANGE ? "geom_linerange" : t == GEOM_DENSITY ? "geom_density"
               : t == GEOM_COL ? "geom_col" : t == GEOM_BAR ? "geom_bar"
               : t == GEOM_HISTOGRAM ? "geom_histogram"
               : t == GEOM_TILE ? (spec->layers[i].hex ? "geom_hex" : "geom_tile")
               : t == GEOM_RECT ? "geom_rect" : t == GEOM_RIBBON ? "geom_ribbon"
               : t == GEOM_RIDGES ? "geom_density_ridges" : NULL;
        }
        if (g0 && spec->colour.is_fill && stroke && !area)
            fprintf(stderr, "cinderplot: warning: aes(fill=) on %s() is drawn as "
                    "colour= (the mark has no separate fill)\n", g0);
        else if (g0 && !spec->colour.is_fill && area && !stroke)
            fprintf(stderr, "cinderplot: warning: aes(colour=) on %s() is drawn as "
                    "fill= (the bars/cells are filled, not outlined)\n", g0);
    }
    return 0;
}
