/* heatmap.c — matrix mode: a C port of wheatmap's anchor-canvas layout,
 * surfaced with ggplot-flavoured names.
 *
 * Architecture note: this is a second ASSEMBLER, not a second layout
 * engine. Placements resolve to plain npc rectangles on a canvas; the
 * canvas is one null cell of a trivial outer gtable (measured chrome),
 * and everything inside is emitted as ordinary grobs. The gtable engine
 * is unchanged.
 *
 * Placement semantics follow wheatmap R (dims.R): default anchor = the
 * previous object; auto size is DATA-PROPORTIONAL — 1/anchor_rows per
 * row of the new object, clamped by min.ratio = 0.02 — so a 1-row
 * annotation above a 20-row heatmap gets 1/20 of its height. pad is in
 * npc, as in wheatmap. After resolution the bounding box of all rects
 * is normalized back into [0,1]. */
#include "cinderplot.h"
#include <cairo-pdf.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIN_RATIO 0.02

#define RASTER_MAX_CELLS 25000000L      /* ~100 MB ARGB buffer ceiling */

/* colour -> cairo ARGB32 pixel (native-endian 0xAARRGGBB, opaque) */
static uint32_t col_argb(Col c) {
    int r = (int)(c.r * 255 + 0.5), g = (int)(c.g * 255 + 0.5), b = (int)(c.b * 255 + 0.5);
    r = r < 0 ? 0 : r > 255 ? 255 : r;
    g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* Legend geometry (LEG_*) lives in the header beside legend.c, which draws
 * the key and the colourbar for this mode and the track browser alike. */
#define ANN_LEAD (3.5 * MM)         /* in-situ label leader horizontal span (pt) */
/* a horizontal band's leader drop: label.size=/label.min.size= let the labels
 * spread far past their runs, and a leader that short then lies almost flat */
#define ANN_LEAD_H(o) ((o)->label_size > 0 || (o)->label_min_size > 0 ? 3 * ANN_LEAD : ANN_LEAD)
/* labels=data run labels: annotation(label.size=) in pt, else the row-name size */
#define ANN_LAB_SZ(o) ((o)->label_size > 0 ? (o)->label_size : SZ_AXTITLE(SZ_BASE))
#define HM_CELL_BASE 8.0            /* auto-fit: target heatmap cell edge (pt) */
#define HM_MIN_PT (2.0 * 72)        /* auto-fit: figure size clamps */
#define HM_MAX_PT (30.0 * 72)

/* Set once per render_heatmap() call, read by the legend and label helpers
 * that do not take the spec: a colour-bar label's line height (a standing
 * bar's top label rises half of it above the bar, into the title's space);
 * guide_colourbar(direction="horizontal") on a side legend (right_of/left_of
 * lays the bar flat, labels beneath, instead of standing it up); and
 * scale_x_discrete(angle=) for the column names (<0 = on end, the default). */
static double g_leg_lab_h;
static int g_cbar_flat;
static double g_col_angle = -1;

typedef struct {
    const HMObj *o;
    double l, b, w, h;              /* npc canvas rect (y up) */
    int nr, nc;
    Matrix *m;                      /* heatmap */
    int *roword, *coword;           /* heatmap: display slot -> data index */
    HClust *rowclust, *colclust;    /* heatmap: trees (NULL if unclustered) */
    int ann_n, ann_horiz;           /* annotation */
    Col *ann_col;                   /* data order */
    int *ann_ord;                   /* annotation: display slot -> data index */
    Factor *ann_f; Col *ann_pal;    /* annotation: discrete levels + colours */
    /* What a DISCRETE legend keys off, whatever drew it: a categorical
     * annotation's factor, or a categorical heatmap's level set. One pair of
     * fields so the key is measured and drawn by one code path. */
    Factor *key_f; Col *key_pal;
    char **key_lab;                 /* what the key prints per level: the levels,
                                     * or scale_fill_manual(labels=) renames */
    const char *ann_name;           /* annotation: source column name */
    int ann_continuous;             /* annotation: numeric (own colorbar)? */
    double ann_dmin, ann_dmax;      /* annotation: continuous scale range */
    FillScale ann_fill;             /* annotation: continuous colormap */
    int target, leg_discrete;       /* legend: source obj index; discrete key? */
    double leg_across;              /* legend: measured block width, pt (pass B) */
    int leg_col;                    /* legend: which column of its side's stack */
    int leg_kcols; double leg_cellw; /* flat discrete key: grid columns, cell width pt */
    double leg_colshift;            /* legend: pt its column sits outward of the first */
    double leg_ovl;                 /* flat side colourbar: pt its first label overhangs
                                     * the bar's left end (the bar starts that far in) */
    int anchor;                     /* index of the object placed against (-1 = none) */
    HClust *tree; int dir, nleaf;   /* dendrogram */
    int *slot;                      /* dendrogram: data index -> display slot */
} RObj;

/* dendrogram orientations */
enum { DEND_LEFT, DEND_RIGHT, DEND_TOP, DEND_BENEATH };

/* cluster the rows (dim==0) or cols (dim==1) of m; returns tree, fills
 * a freshly-malloc'd display-order array into *ord (display slot -> data) */
static HClust *cluster_dim(const Matrix *m, int dim, int **ord, char *err) {
    int n = dim == 0 ? m->nr : m->nc;
    int p = dim == 0 ? m->nc : m->nr;
    const char *what = dim == 0 ? "rows" : "columns";
    /* say which axis failed: under cluster=both a 1-row matrix otherwise
     * reports "need at least 2 observations" with no way to tell which */
    if (n < 2) {
        snprintf(err, CP_ERRLEN, "clustering %s: need at least 2 %s, the matrix has %d",
                 what, what, n);
        return NULL;
    }
    double *obs = cp_xmalloc((size_t)n * p * sizeof(double));
    for (int i = 0; i < n; i++)
        for (int k = 0; k < p; k++)
            obs[(size_t)i * p + k] = dim == 0 ? m->v[(size_t)i * m->nc + k]
                                              : m->v[(size_t)k * m->nc + i];
    char cerr[CP_ERRLEN];
    HClust *h = hclust_ward(obs, n, p, cerr);
    free(obs);
    if (!h) { snprintf(err, CP_ERRLEN, "clustering %s: %.*s", what, CP_ERRLEN - 32, cerr); return NULL; }
    *ord = cp_xmalloc(n * sizeof(int));
    memcpy(*ord, h->order, n * sizeof(int));
    return h;
}

/* Cluster within the blocks of a split (ComplexHeatmap's column_split with
 * cluster_column_slices = FALSE): the blocks follow the split annotation's
 * level order, ward.D2 orders each block on its own, and one HClust holds
 * every block's merges plus HIDDEN joins between the block roots, so a
 * dendrogram draws one tree per block on a common height scale. `grp[i]` is
 * the block of data index i (-1 = no level, gathered last); dim as in
 * cluster_dim. Writes the display order into ord (n entries). */
static HClust *cluster_within(const Matrix *m, int dim, const int *grp, int ngrp,
                              int *ord, char *err) {
    int n = dim == 0 ? m->nr : m->nc, p = dim == 0 ? m->nc : m->nr;
    HClust *H = cp_xcalloc(1, sizeof(HClust));
    H->n = n;
    H->merge = cp_xmalloc((size_t)(n > 1 ? n - 1 : 1) * sizeof *H->merge);
    H->height = cp_xmalloc((size_t)(n > 1 ? n - 1 : 1) * sizeof(double));
    H->hidden = cp_xcalloc((size_t)(n > 1 ? n - 1 : 1), 1);
    H->order = ord;
    int *mem = cp_xmalloc(n * sizeof(int));
    int nord = 0, nstep = 0, prev_root = 0, have_root = 0;   /* R refs: <0 leaf, >0 step */
    double hmax = 0;
    for (int g = 0; g <= ngrp; g++) {                /* g == ngrp: the NA block */
        int k = 0;
        for (int i = 0; i < n; i++)
            if ((g < ngrp ? grp[i] == g : grp[i] < 0)) mem[k++] = i;
        if (!k) continue;
        int root;
        if (k == 1) {
            ord[nord++] = mem[0];
            root = -(mem[0] + 1);
        } else {
            double *obs = cp_xmalloc((size_t)k * p * sizeof(double));
            for (int a = 0; a < k; a++)
                for (int q = 0; q < p; q++)
                    obs[(size_t)a * p + q] = dim == 0 ? m->v[(size_t)mem[a] * m->nc + q]
                                                      : m->v[(size_t)q * m->nc + mem[a]];
            char cerr[CP_ERRLEN];
            HClust *h = hclust_ward(obs, k, p, cerr);
            free(obs);
            if (!h) {
                snprintf(err, CP_ERRLEN, "clustering within a split block: %.*s",
                         CP_ERRLEN - 40, cerr);
                free(mem); return NULL;
            }
            int off = nstep;
            for (int s = 0; s < k - 1; s++) {
                for (int e = 0; e < 2; e++) {
                    int v = h->merge[s][e];
                    H->merge[nstep][e] = v < 0 ? -(mem[-v - 1] + 1) : v + off;
                }
                H->height[nstep] = h->height[s];
                if (h->height[s] > hmax) hmax = h->height[s];
                nstep++;
            }
            for (int a = 0; a < k; a++) ord[nord++] = mem[h->order[a]];
            root = nstep;                            /* 1-based step of the block root */
        }
        if (have_root) {                             /* hidden join to the blocks so far */
            H->merge[nstep][0] = prev_root; H->merge[nstep][1] = root;
            H->hidden[nstep] = 1;
            nstep++;
            prev_root = nstep;
        } else { prev_root = root; have_root = 1; }
    }
    for (int s = 0; s < nstep; s++)                  /* joins sit above every block */
        if (H->hidden[s]) H->height[s] = hmax * 1.05 + 1e-9;
    free(mem);
    return H;
}

static const char *cluster_word(ClusterMode c) {
    return c == CL_ROWS ? "rows" : c == CL_COLS ? "cols" : c == CL_BOTH ? "both"
         : c == CL_DIAGONAL ? "diagonal" : c == CL_SYMMETRIC ? "symmetric" : "none";
}

static int *identity(int n) {
    int *v = cp_xmalloc(n * sizeof(int));
    for (int i = 0; i < n; i++) v[i] = i;
    return v;
}

/* Order the columns so a same-named column sits opposite its row.
 *
 * The confusion matrix is the case this exists for: the two axes share a
 * vocabulary and the figure exists to show the diagonal, which neither existing
 * mode preserves -- cluster=both orders the axes independently and scatters it,
 * and cluster=none keeps it only when the columns happen to arrive in the row
 * order, which they do not (they are whatever the model predicted).
 *
 * Matching is against `roword`, the row order actually being displayed, so the
 * caller decides whether the diagonal follows the input rows (cluster=diagonal)
 * or a clustered order (cluster=symmetric). Columns no row claims keep their
 * input order at the end: a model can predict a class the truth set never
 * contains, and dropping it would silently discard data.
 *
 * Returns a fresh display order, or NULL with `err` set. */
static int *diagonal_cols(const Matrix *m, const int *roword, char *err) {
    if (!m->rn) {
        snprintf(err, CP_ERRLEN, "cluster=diagonal/symmetric needs row names to "
                 "match the columns against; give the matrix a first text column");
        return NULL;
    }
    int *ord = cp_xmalloc(m->nc * sizeof(int));
    char *taken = cp_xcalloc(m->nc, 1);
    int n = 0;
    for (int i = 0; i < m->nr && n < m->nc; i++) {
        const char *want = m->rn[roword[i]];
        for (int c = 0; c < m->nc; c++)
            if (!taken[c] && !strcmp(m->cn[c], want)) { ord[n++] = c; taken[c] = 1; break; }
    }
    for (int c = 0; c < m->nc; c++) if (!taken[c]) ord[n++] = c;
    free(taken);
    return ord;
}

/* csv.c's is_na, which is static there. Repeated rather than exported because
 * it is three string compares and the alternative is a header entry for a
 * predicate nothing else needs. */
static int cell_is_na(const char *s) {
    return !*s || !strcmp(s, "NA") || !strcmp(s, "na") || !strcmp(s, "NaN");
}

static int cmp_lev_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* One cell's category label, or NULL for NA. Numeric cells are formatted the
 * way factor_make() formats a numeric factor's levels, so a 0/1/2 call matrix
 * keys as "0"/"1"/"2" and its legend reads like the file. */
static const char *cell_level(const Column *col, int r, char *buf, size_t cap) {
    if (col->type == COL_STR)
        return cell_is_na(col->str[r]) ? NULL : col->str[r];
    if (isnan(col->num[r])) return NULL;
    fmt_num(col->num[r], buf, cap);
    return buf;
}

/* Fill a DISCRETE matrix: every value column's cells become level indices.
 * Levels sort numerically when every value column is numeric (the coded-call
 * matrix) and lexically otherwise, which is factor_make()'s rule and therefore
 * R's. The numeric case is cp_numeric_levels, the routine a matrix() track's
 * discrete=TRUE uses too, so the two modes key a 0/1/2 file identically. The
 * level set is per-matrix here; render_heatmap() unifies it across heatmaps
 * afterwards. */
static int matrix_levels(Matrix *m, const DataFrame *df, int c0, int all_num, char *err) {
    if (all_num) {
        for (int c = 0; c < m->nc; c++)
            for (int r = 0; r < df->nrow; r++)
                m->v[(size_t)r * m->nc + c] = df->cols[c + c0].num[r];
        char **lv; double *uv;
        int n = cp_numeric_levels(m->v, (long)m->nr * m->nc, &lv, &uv,
                                  "discrete heatmap fill", err);
        if (n < 0) return -1;
        free(uv);
        m->discrete = 1; m->nlev = n; m->levels = lv;
        return 0;
    }
    long cells = (long)df->nrow * m->nc;
    int cap = cells < HM_MAXLEV ? (int)cells : HM_MAXLEV + 1;
    char **lv = cp_xcalloc((size_t)cap, sizeof(char *));
    int n = 0;
    for (int c = 0; c < m->nc; c++) {
        const Column *col = &df->cols[c + c0];
        for (int r = 0; r < df->nrow; r++) {
            char buf[32];
            const char *s = cell_level(col, r, buf, sizeof buf);
            if (!s) continue;
            int seen = 0;
            for (int i = 0; i < n && !seen; i++) seen = !strcmp(lv[i], s);
            if (seen) continue;
            if (n == cap) {
                /* A categorical fill with this many keys is not a figure a
                 * reader can use, and it is far more often a continuous matrix
                 * that landed here by accident. Say both. */
                snprintf(err, CP_ERRLEN, "discrete heatmap fill: the matrix has more than "
                         "%d distinct values (the cap, as for scale_*_manual); a "
                         "categorical key that long is unreadable -- collapse the rare "
                         "categories, or drop discrete=TRUE if the values are measurements",
                         HM_MAXLEV);
                free(lv);
                return -1;
            }
            lv[n++] = cp_xstrdup(s);
        }
    }
    if (n == 0) {
        snprintf(err, CP_ERRLEN, "discrete heatmap fill: every cell of the matrix is NA, "
                 "so there are no categories to colour");
        free(lv);
        return -1;
    }
    qsort(lv, n, sizeof(char *), cmp_lev_str);
    m->discrete = 1; m->nlev = n; m->levels = lv;
    for (int c = 0; c < m->nc; c++) {
        const Column *col = &df->cols[c + c0];
        for (int r = 0; r < df->nrow; r++) {
            char buf[32];
            const char *s = cell_level(col, r, buf, sizeof buf);
            double slot = NAN;
            for (int i = 0; s && i < n; i++)
                if (!strcmp(lv[i], s)) { slot = i; break; }
            m->v[(size_t)r * m->nc + c] = slot;
        }
    }
    return 0;
}

/* `want_discrete`: 0 = read the cell types (text => categorical), 1 =
 * heatmap(discrete=TRUE) (numeric codes ARE categories), -1 =
 * heatmap(discrete=FALSE) (numbers, so text is the error it always was). */
static Matrix *matrix_from_df(const DataFrame *df, int want_discrete, char *err) {
    int c0 = df->ncol && df->cols[0].type == COL_STR ? 1 : 0;
    Matrix *m = cp_xcalloc(1, sizeof *m);
    m->nr = df->nrow;
    m->nc = df->ncol - c0;
    if (m->nc < 1) {
        /* A one-column categorical file is the shape people reach for first,
         * and "no numeric columns" reads as nonsense against it: the single
         * column was eaten as row names. */
        snprintf(err, CP_ERRLEN, c0 ? "matrix csv has only one column, and a leading "
                 "text column is read as the row names; a heatmap needs at least one "
                 "value column beside them"
                 : "matrix csv has no numeric columns");
        free(m); return NULL;
    }
    m->rn = c0 ? df->cols[0].str : NULL;
    m->cn = cp_xmalloc(m->nc * sizeof(char *));
    m->v = cp_xmalloc((size_t)m->nr * m->nc * sizeof(double));
    int nnum = 0, nstr = 0, first_str = -1, first_num = -1;
    for (int c = 0; c < m->nc; c++) {
        const Column *col = &df->cols[c + c0];
        m->cn[c] = col->name;
        if (col->type == COL_NUM) { nnum++; if (first_num < 0) first_num = c; }
        else { nstr++; if (first_str < 0) first_str = c; }
    }
    /* The fill kind. Text cells cannot be a continuous ramp, so they decide it
     * on their own; numbers stay numbers unless discrete=TRUE says the codes
     * are categories. A matrix that is PART text is the ambiguous one -- either
     * a stray word in a numeric column or a category column in a text matrix,
     * and guessing gets one of those silently wrong -- so it names both sides
     * and stops. */
    int discrete = want_discrete == 1 || (want_discrete == 0 && nstr > 0);
    if (want_discrete != 1 && nstr > 0 && nnum > 0) {
        snprintf(err, CP_ERRLEN, "matrix mixes numeric and text columns (`%s` is numeric, "
                 "`%s` is text): a heatmap fill is either a continuous ramp over numbers "
                 "or a discrete key over categories. Fix the stray values, or say "
                 "heatmap(discrete=TRUE) to read every cell as a category",
                 m->cn[first_num], m->cn[first_str]);
        free(m->cn); free(m->v); free(m);
        return NULL;
    }
    if (!discrete && nstr > 0) {
        snprintf(err, CP_ERRLEN, "matrix column `%s` is not numeric%s", m->cn[first_str],
                 want_discrete == -1 ? " (heatmap(discrete=FALSE) asked for numbers)" : "");
        free(m->cn); free(m->v); free(m);
        return NULL;
    }
    if (discrete) {
        if (matrix_levels(m, df, c0, nnum == m->nc, err)) {
            free(m->cn); free(m->v); free(m);
            return NULL;
        }
        return m;
    }
    for (int c = 0; c < m->nc; c++) {
        const Column *col = &df->cols[c + c0];
        for (int r = 0; r < df->nrow; r++)
            m->v[(size_t)r * m->nc + c] = col->num[r];
    }
    return m;
}

/* labels=: a count prints in full (a confusion matrix's 1234 read 1.23e+03
 * under %.3g), anything else to three significant digits; -0 is 0 */
static void cell_label(double v, char *buf, size_t cap) {
    if (fabs(v - round(v)) <= 1e-9 * fabs(v)) fmt_num(v, buf, cap);
    else snprintf(buf, cap, "%.3g", v);
}

/* What labels= prints in a cell: the category for a discrete fill, the number
 * for a continuous one. A categorical matrix printing its level INDEX -- 0, 1,
 * 2 -- would be a caption for the palette rather than the data. */
static const char *cell_text(const Matrix *m, const char *fmt, double v,
                             char *buf, size_t cap) {
    int k = (int)v;
    if (m->discrete) return k >= 0 && k < m->nlev ? m->levels[k] : "NA";
    if (fmt) snprintf(buf, cap, fmt, v);   /* label.format=, checked by the parser */
    else cell_label(v, buf, cap);
    return buf;
}

static double text_w(cairo_t *cr, double size, const char *s) {
    cairo_text_extents_t e;
    cairo_set_font_size(cr, size);
    cairo_text_extents(cr, s, &e);
    return e.x_advance;
}

static double clampr(double v) {
    return v < MIN_RATIO ? MIN_RATIO : v > 1.0 / MIN_RATIO ? 1.0 / MIN_RATIO : v;
}

/* legend title: explicit title= wins, else the fill label (continuous) or
 * the annotation column name (discrete); NULL = no title drawn */
static const char *legend_title(const PlotSpec *spec, const RObj *lg, const RObj *src) {
    if (lg->o->title) return lg->o->title;
    if (src->o->type == HM_ANNOTATION) return src->ann_name;
    return spec->lab_fill;
}

/* the scale a continuous legend draws: a numeric annotation uses its own
 * range + colormap; a heatmap target uses the shared fill scale */
static void legend_scale(const RObj *tg, const PlotSpec *spec,
                         double hmin, double hmax,
                         double *lo, double *hi, const FillScale **fs) {
    if (tg->o->type == HM_ANNOTATION && tg->ann_continuous) {
        *lo = tg->ann_dmin; *hi = tg->ann_dmax; *fs = &tg->ann_fill;
    } else {
        *lo = hmin; *hi = hmax; *fs = &spec->fill;
    }
}

/* Resolve an anchor reference. An explicit object name= always wins;
 * failing that, an annotation may be referenced by its data column name
 * (the ergonomic case). Column names are matched as exact bytes, so a
 * name with spaces or punctuation is fine as long as it was quoted in
 * the DSL (right_of("odd name (v2)")). Explicit-name-first keeps a
 * column that happens to collide with an object name unambiguous. */
static int find_obj(RObj *ro, int n, const char *name) {
    for (int i = 0; i < n; i++)
        if (ro[i].o->name && !strcmp(ro[i].o->name, name)) return i;
    for (int i = 0; i < n; i++)
        if (ro[i].o->type == HM_ANNOTATION && ro[i].ann_name
            && !strcmp(ro[i].ann_name, name)) return i;
    return -1;
}

/* The heatmap an object ultimately sits against, through any chain of
 * annotations or dendrograms (B right_of A, A right_of m); NULL if the chain
 * never reaches one. Row/column order and the tree come from here, so a
 * second annotation follows the clustering as the first one does. */
static RObj *chain_heatmap(RObj *ro, RObj *a) {
    while (a && a->o->type != HM_HEATMAP)
        a = a->anchor >= 0 ? &ro[a->anchor] : NULL;
    return a;
}

/* how a user would refer to this object in a placement: its name=, or for
 * an annotation left with the parser's automatic h<N>, its column name */
static const char *obj_ref(const RObj *ro, const RObj *r) {
    char autoname[16];
    snprintf(autoname, sizeof autoname, "h%d", (int)(r - ro) + 1);
    if (r->o->type == HM_ANNOTATION && r->ann_name && !strcmp(r->o->name, autoname))
        return r->ann_name;
    return r->o->name;
}

static const char *place_word(PlaceKind k) {
    return k == PL_TOP_OF ? "top_of" : k == PL_BENEATH ? "beneath"
         : k == PL_RIGHT_OF ? "right_of" : "left_of";
}

/* map (leaf fraction lf in [0,1], depth fraction df in [0,1]) to canvas
 * npc for a dendrogram of the given orientation and rect. df=0 is the
 * leaf edge (touching the heatmap); df=1 is the root. */
static void dend_xy(const RObj *r, double lf, double df, double *x, double *y) {
    switch (r->dir) {
    case DEND_LEFT:    *x = r->l + r->w * (1 - df); *y = r->b + r->h * (1 - lf); break;
    case DEND_RIGHT:   *x = r->l + r->w * df;       *y = r->b + r->h * (1 - lf); break;
    case DEND_TOP:     *x = r->l + r->w * lf;       *y = r->b + r->h * df;       break;
    default:           *x = r->l + r->w * lf;       *y = r->b + r->h * (1 - df); break;
    }
}

static void dend_seg(GTable *T, int CR, int CC, const RObj *r,
                     double lf0, double df0, double lf1, double df1) {
    double x0, y0, x1, y1;
    dend_xy(r, lf0, df0, &x0, &y0);
    dend_xy(r, lf1, df1, &x1, &y1);
    Grob *g = gt_add(T, G_LINE, CR, CC, CR, CC);
    g->col = C_BLACK; g->lw = lw_pt(0.5);
    g->x0 = x0; g->y0 = y0; g->x1 = x1; g->y1 = y1;
}

/* draw the tree as inverted-U brackets; positions bottom-up over merges */
static void draw_dendro(GTable *T, int CR, int CC, const RObj *r) {
    HClust *t = r->tree;
    int nn = t->n;
    double maxh = 0;                /* the tallest DRAWN merge sets the scale */
    for (int s = 0; s < nn - 1; s++)
        if (!(t->hidden && t->hidden[s]) && t->height[s] > maxh) maxh = t->height[s];
    if (maxh <= 0) maxh = 1;
    double *npos = cp_xmalloc((nn - 1) * sizeof(double));   /* node leaf-fraction */
    for (int s = 0; s < nn - 1; s++) {
        int a = t->merge[s][0], b = t->merge[s][1];
        double pa = a < 0 ? (r->slot[-a - 1] + 0.5) / nn : npos[a - 1];
        double pb = b < 0 ? (r->slot[-b - 1] + 0.5) / nn : npos[b - 1];
        double ha = a < 0 ? 0 : t->height[a - 1] / maxh;
        double hb = b < 0 ? 0 : t->height[b - 1] / maxh;
        double hs = t->height[s] / maxh;
        if (t->hidden && t->hidden[s]) {    /* a join between split blocks */
            npos[s] = (pa + pb) / 2;
            continue;
        }
        dend_seg(T, CR, CC, r, pa, ha, pa, hs);         /* riser A */
        dend_seg(T, CR, CC, r, pb, hb, pb, hs);         /* riser B */
        dend_seg(T, CR, CC, r, pa, hs, pb, hs);         /* crossbar */
        npos[s] = (pa + pb) / 2;
    }
    free(npos);
}

/* one legend's block height in npc (content + title), vertical stacking */
static double legend_block_h(const RObj *r, const RObj *tg, const char *title,
                             double baseH, double ch_pt) {
    double titleSpace = title ? (baseH + TXT_GAP) / ch_pt : 0;
    int rows = r->leg_discrete ? tg->key_f->nlev : 0;
    if (r->leg_discrete && r->leg_kcols > 1)       /* a side key wrapped into columns */
        rows = (rows + r->leg_kcols - 1) / r->leg_kcols;
    double content = r->leg_discrete
        ? rows * LEG_GRID / ch_pt + (rows - 1) * LEG_GAP / ch_pt
        : g_cbar_flat ? (CBAR_THICK(0) + TICK_LEN + TXT_GAP + g_leg_lab_h) / ch_pt
        : (CBAR_LEN(1) + (title ? g_leg_lab_h / 2 : 0)) / ch_pt;
    return content + titleSpace;
}

/* The tallest single side legend (right_of / left_of), in pt. A stack too
 * tall for the canvas wraps into columns (pack below); one legend taller
 * than the canvas cannot, and grows it instead. 0 = none. */
static double legend_tallest_pt(const RObj *ro, int n, const PlotSpec *spec,
                                double baseH) {
    double best = 0;
    for (int i = 0; i < n; i++) {
        const RObj *r = &ro[i];
        if (r->o->type != HM_LEGEND) continue;
        if (r->o->place.kind != PL_RIGHT_OF && r->o->place.kind != PL_LEFT_OF) continue;
        if (r->leg_discrete) continue;      /* a key wraps into columns instead */
        const char *title = legend_title(spec, r, &ro[r->target]);
        double h = legend_block_h(r, &ro[r->target], title, baseH, 1.0);
        if (h > best) best = h;
    }
    return best;
}

/* draw one legend. Vertical legends (right/left) are drawn from `blockTop`
 * (npc y of the block's top) downward, so a caller can stack them.
 * Horizontal legends (top/beneath) centre themselves on the target. `shift`
 * (pt) pushes the whole legend outward past same-side row/col labels. */
/* Spread label anchors so adjacent labels stay >= gap apart while sitting as
 * close as possible to their desired positions y0 (npc, y-up, DECREASING with
 * index = top->bottom). L2-optimal via pool-adjacent-violators, then the whole
 * stack is shifted to fit within [ylo,yhi]. Deterministic (no RNG). */
static void spread_labels(const double *y0, int n, double gap,
                          double ylo, double yhi, double *y1) {
    if (n <= 0) return;
    /* a[i] = -y0[i] is INCREASING; a spacing q[i+1]-q[i] >= gap becomes
     * "r[i] = q[i] - i*gap is non-decreasing" — isotonic regression of c[i]. */
    double *val = cp_xmalloc(n * sizeof(double));
    int *len = cp_xmalloc(n * sizeof(int));
    int m = 0;
    for (int i = 0; i < n; i++) {
        val[m] = -y0[i] - i * gap; len[m] = 1; m++;
        while (m > 1 && val[m - 1] < val[m - 2]) {          /* pool violators */
            double tot = val[m - 1] * len[m - 1] + val[m - 2] * len[m - 2];
            int L = len[m - 1] + len[m - 2];
            val[m - 2] = tot / L; len[m - 2] = L; m--;
        }
    }
    int idx = 0;
    for (int b = 0; b < m; b++)
        for (int k = 0; k < len[b]; k++, idx++)
            y1[idx] = -(val[b] + idx * gap);               /* q[i]=r[i]+i*gap; y1=-q */
    double top = y1[0], bot = y1[n - 1];                    /* top >= bot (y-up) */
    double shift = top > yhi ? yhi - top : bot < ylo ? ylo - bot : 0;
    for (int i = 0; i < n; i++) y1[i] += shift;
    free(val); free(len);
}

/* spread_labels for labels of different widths along x, INCREASING with
 * index: label i is w[i] wide, and neighbours keep pad between them. Same
 * L2-optimal pool-adjacent-violators, on r[i] = x[i] - c[i] where c[i] is
 * the summed half-widths and pads before i; then shifted inside [lo, hi]. */
static void spread_labels_w(const double *x0, const double *w, int n, double pad,
                            double lo, double hi, double *x1) {
    if (n <= 0) return;
    double *c = cp_xmalloc(n * sizeof(double));
    c[0] = 0;
    for (int i = 1; i < n; i++) c[i] = c[i - 1] + (w[i - 1] + w[i]) / 2 + pad;
    double *val = cp_xmalloc(n * sizeof(double));
    int *len = cp_xmalloc(n * sizeof(int));
    int m = 0;
    for (int i = 0; i < n; i++) {
        val[m] = x0[i] - c[i]; len[m] = 1; m++;
        while (m > 1 && val[m - 1] < val[m - 2]) {
            double tot = val[m - 1] * len[m - 1] + val[m - 2] * len[m - 2];
            int L = len[m - 1] + len[m - 2];
            val[m - 2] = tot / L; len[m - 2] = L; m--;
        }
    }
    int idx = 0;
    for (int b = 0; b < m; b++)
        for (int k = 0; k < len[b]; k++, idx++) x1[idx] = val[b] + c[idx];
    double left = x1[0] - w[0] / 2, right = x1[n - 1] + w[n - 1] / 2;
    double shift = left < lo ? lo - left : right > hi ? hi - right : 0;
    for (int i = 0; i < n; i++) x1[i] += shift;
    free(c); free(val); free(len);
}

static void draw_one_legend(GTable *T, const RObj *r, const RObj *tg,
                            const PlotSpec *spec, double dmin, double dmax,
                            const char *title, double baseH,
                            double cw_pt, double ch_pt, double blockTop,
                            double shift) {
#define LPTX(pt) ((pt) / cw_pt)
#define LPTY(pt) ((pt) / ch_pt)
    Grob *g;
    PlaceKind pk = r->o->place.kind;
    int vert = pk == PL_RIGHT_OF || pk == PL_LEFT_OF;
    double gapx = HALF_LINE + shift;                /* gap from canvas edge, incl. label shift */
    double titleSpace = title ? LPTY(baseH + TXT_GAP) : 0;
    double topY, leftX;

    if (r->leg_discrete && !vert) {                 /* flat key: a swatch grid */
        Factor *f = tg->key_f; Col *pal = tg->key_pal;
        int rows = (f->nlev + r->leg_kcols - 1) / r->leg_kcols;
        double gridH = LPTY(rows * LEG_GRID + (rows - 1) * LEG_GAP);
        double sx = tg->l;                          /* left-aligned under its target */
        double top = pk == PL_BENEATH ? 0 - LPTY(gapx) - titleSpace
                                      : 1 + LPTY(gapx) + gridH;
        cp_key_draw_grid(T, T->nrow - 2, 1, tg->key_lab, pal, f->nlev, r->leg_kcols,
                         r->leg_cellw, sx, top, cw_pt, ch_pt, 1);
        topY = top; leftX = sx;                     /* the title rests on the grid */
    } else if (r->leg_discrete && r->leg_kcols > 1) {   /* side key in columns */
        Factor *f = tg->key_f; Col *pal = tg->key_pal;
        double topEdge = blockTop - titleSpace;
        double sx = pk == PL_RIGHT_OF ? 1 + LPTX(gapx) : 0 - LPTX(gapx + r->leg_across);
        cp_key_draw_grid(T, T->nrow - 2, 1, tg->key_lab, pal, f->nlev, r->leg_kcols,
                         r->leg_cellw, sx, topEdge, cw_pt, ch_pt, 0);
        topY = blockTop; leftX = sx;
    } else if (r->leg_discrete) {                   /* categorical key */
        Factor *f = tg->key_f; Col *pal = tg->key_pal;
        double topEdge = blockTop - titleSpace;
        /* a left key is a block whose RIGHT edge meets the gutter: its
         * labels run rightward from the swatches, and anchoring the swatch
         * there put them over the row names */
        double sx = pk == PL_RIGHT_OF ? 1 + LPTX(gapx)
                  : 0 - LPTX(gapx + fmax(r->leg_across, LEG_GRID));
        cp_key_draw(T, T->nrow - 2, 1, tg->key_lab, pal, f->nlev, sx, topEdge, cw_pt, ch_pt);
        topY = blockTop; leftX = sx;
    } else {                                        /* continuous colorbar */
        double lo, hi; const FillScale *fs;
        legend_scale(tg, spec, dmin, dmax, &lo, &hi, &fs);
        /* a side legend stands its bar up unless guide_colourbar(direction=
         * "horizontal") lays it flat under the title, labels beneath */
        int flat = vert && g_cbar_flat, bvert = vert && !flat;
        double barT = bvert ? LPTX(CBAR_THICK(1)) : LPTY(CBAR_THICK(0));
        double barL = bvert ? LPTY(CBAR_LEN(1)) : LPTX(CBAR_LEN(0));
        double bx0, by0;
        if (flat) {
            by0 = blockTop - titleSpace - barT;
            bx0 = pk == PL_RIGHT_OF ? 1 + LPTX(gapx + r->leg_ovl)
                                    : 0 - LPTX(gapx + r->leg_across - r->leg_ovl);
        } else if (vert) {
            /* the top break's label is centred on the bar's end, so half of
             * it rises above the bar: the title clears that, not the bar */
            double ovh = title ? LPTY(g_leg_lab_h / 2) : 0;
            by0 = blockTop - titleSpace - ovh - barL;
            bx0 = pk == PL_RIGHT_OF ? 1 + LPTX(gapx) : 0 - LPTX(gapx) - barT;
        } else {
            double xc = tg->l + tg->w / 2;
            double hts = title ? LPTY(baseH + TXT_GAP) : 0;
            bx0 = xc - barL / 2;
            by0 = pk == PL_BENEATH ? 0 - LPTY(gapx) - hts - barT
                                   : 1 + LPTY(gapx) + hts;
        }
        /* labels sit outward: right of a right-hand bar, above a top one */
        int dir = flat ? -1 : pk == PL_RIGHT_OF || pk == PL_TOP_OF ? 1 : -1;
        cp_colourbar_draw(T, T->nrow - 2, 1, fs, lo, hi, bvert, dir, bx0, by0, cw_pt, ch_pt);
        topY = vert ? blockTop : by0 + barT;
        leftX = flat ? 1 + LPTX(gapx) : bx0;
    }
    /* the title starts at the block's left edge; for a left legend that is
     * the measured block width out from the gutter, not the bar, or a title
     * wider than its bar runs right over the row names */
    if (pk == PL_LEFT_OF) leftX = 0 - LPTX(gapx + r->leg_across);
    if (title) {
        g = gt_add(T, G_TEXT, T->nrow - 2, 1, T->nrow - 2, 1);
        g->str = title; g->size = SZ_LEGEND_TITLE; g->col = C_BLACK;
        g->tx = leftX; g->ty = vert ? topY : topY + LPTY(TXT_GAP);
        g->hj = 0; g->va = vert ? V_TOP : V_BOTTOM;
    }
#undef LPTX
#undef LPTY
}

/* Where an object's title= goes. A vertical band (left_of/right_of) given
 * neither title.side= nor title.angle= stands it on end below the band, as
 * ComplexHeatmap names row annotations: above it, two thin bands' titles and
 * the heatmap's own title all started at the same corner and overprinted. */
static Side title_side_of(const RObj *r) {
    const HMObj *o = r->o;
    if (o->type == HM_ANNOTATION && o->title && !r->ann_horiz && !o->title_side_set
        && o->title_angle != 90)
        return SIDE_BOTTOM;
    return o->title_side;
}

/* How far this object's row/column names stick out on `side`, in points, or 0
 * when it draws no labels there. The same band is reserved twice, for two
 * different reasons: as a page margin when it faces out of the figure, and as a
 * gutter when it faces another panel. One measurement, so the two cannot drift.
 * Column names are drawn rotated, so their extent along the axis is the text
 * width either way. */
static double label_band(cairo_t *cr, const RObj *r, Side side) {
    /* an annotation's side title (title.side=left/right) sits against its
     * band the way a row name sits against its row */
    if (r->o->type == HM_ANNOTATION) {
        /* labels=data on a horizontal band: the run names stand outward,
         * above a top_of band and below a beneath one, at the end of a
         * leader -- a band of ANN_LEAD plus one text line on that side */
        if (r->o->label_data && r->ann_horiz && r->ann_f) {
            Side out = r->o->place.kind == PL_BENEATH ? SIDE_BOTTOM : SIDE_TOP;
            if (side == out) {
                if (r->o->label_angle == 90) {    /* on end: the longest name */
                    double wmax = 0;
                    for (int k = 0; k < r->ann_f->nlev; k++) {
                        double tw = text_w(cr, ANN_LAB_SZ(r->o), r->ann_f->levels[k]);
                        if (tw > wmax) wmax = tw;
                    }
                    return ANN_LEAD_H(r->o) + TXT_GAP * 0.5 + wmax;
                }
                cairo_font_extents_t fe;
                cairo_set_font_size(cr, ANN_LAB_SZ(r->o));
                cairo_font_extents(cr, &fe);
                return ANN_LEAD_H(r->o) + TXT_GAP * 0.5 + fe.ascent + fe.descent;
            }
        }
        return r->o->title && title_side_of(r) == side
             ? TXT_GAP + text_w(cr, SZ_AXTITLE(SZ_BASE), r->o->title) : 0;
        /* (title.side="bottom" on a vertical band stands the title on end
         * below it: the same text-width band, on SIDE_BOTTOM) */
    }
    if (r->o->type != HM_HEATMAP || !r->m) return 0;
    const Matrix *m = r->m;
    int row = side == SIDE_LEFT || side == SIDE_RIGHT;
    if (row ? (r->o->rownames != side || !m->rn)
            : (r->o->colnames != side || !m->cn)) return 0;
    int n = row ? m->nr : m->nc;
    char **lab = row ? m->rn : m->cn;
    double wmax = 0;
    for (int k = 0; k < n; k++) {
        double tw = text_w(cr, SZ_TICK, lab[k]);
        if (tw > wmax) wmax = tw;
    }
    if (!row && g_col_angle >= 0 && g_col_angle < 90) {
        /* scale_x_discrete(angle=): a name leaning at a reaches w sin a
         * out plus its line height's cos a share (0 = flat, one line) */
        cairo_font_extents_t fe;
        cairo_set_font_size(cr, SZ_TICK);
        cairo_font_extents(cr, &fe);
        double a = g_col_angle * M_PI / 180, fh = fe.ascent + fe.descent;
        return TXT_GAP + wmax * sin(a) + fh * cos(a);
    }
    return TXT_GAP + wmax;
}

/* A title sits above its object, so it occupies the same gap that top-facing
 * labels do and has to be reserved the same way. */
static double title_band(cairo_t *cr, const RObj *r) {
    if (!r->o->title || r->o->type == HM_LEGEND || title_side_of(r)) return 0;
    if (r->o->title_angle == 90)            /* on end above a vertical band */
        return TXT_GAP + text_w(cr, SZ_AXTITLE(SZ_BASE), r->o->title);
    cairo_font_extents_t fe;
    cairo_set_font_size(cr, SZ_BASE);
    cairo_font_extents(cr, &fe);
    (void)r;
    return fe.ascent + fe.descent + HALF_LINE / 2;
}

/* The widest band among the objects whose `side` edge lies on coordinate `at`. */
/* ... counting only objects whose span ALONG the boundary overlaps
 * [lo, hi]: a top band's left title shares the heatmap's left edge but not
 * its rows, so it must not push a left_of row annotation out of its way
 * (ComplexHeatmap: row annotations hug the matrix; the band's title sits in
 * the band's own row). */
static double max_band_at(cairo_t *cr, const RObj *ro, int n, Side side, double at,
                          double lo, double hi) {
    double best = 0;
    for (int i = 0; i < n; i++) {
        const RObj *r = &ro[i];
        double edge = side == SIDE_BOTTOM ? r->b
                    : side == SIDE_TOP    ? r->b + r->h
                    : side == SIDE_LEFT   ? r->l
                                          : r->l + r->w;
        if (fabs(edge - at) > 1e-6) continue;
        int horiz_edge = side == SIDE_BOTTOM || side == SIDE_TOP;
        double s0 = horiz_edge ? r->l : r->b, s1 = horiz_edge ? r->l + r->w : r->b + r->h;
        if (s1 <= lo + 1e-9 || s0 >= hi - 1e-9) continue;   /* no shared rows/columns */
        double e = label_band(cr, r, side);
        if (side == SIDE_TOP) e += title_band(cr, r);
        if (e > best) best = e;
    }
    return best;
}

/* Compare two level LABELS as numbers. Only used when every label in the
 * figure parses as one, so the ordering is a total order. */
static int cmp_lab_num(const void *a, const void *b) {
    double x = strtod(*(char *const *)a, NULL), y = strtod(*(char *const *)b, NULL);
    return x < y ? -1 : x > y ? 1 : 0;
}

/* Unify the level sets of the figure's discrete heatmaps onto ONE vocabulary
 * and remap every matrix onto it, so a stacked pair of call matrices shares a
 * single key and "MUT" is the same colour in both. The union sorts numerically
 * when every label is a number (a 0/1/2 code matrix) and lexically otherwise,
 * which is factor_make()'s rule -- so a lone heatmap keeps the order it
 * already had. */
static int unify_levels(RObj *ro, int n, Factor *key, char *err) {
    char *lab[HM_MAXLEV];
    int nl = 0;
    for (int i = 0; i < n; i++) {
        if (ro[i].o->type != HM_HEATMAP || !ro[i].m->discrete) continue;
        Matrix *m = ro[i].m;
        for (int k = 0; k < m->nlev; k++) {
            int seen = 0;
            for (int j = 0; j < nl && !seen; j++) seen = !strcmp(lab[j], m->levels[k]);
            if (seen) continue;
            if (nl == HM_MAXLEV) {
                snprintf(err, CP_ERRLEN, "the heatmaps together have more than %d distinct "
                         "values; one discrete key describes the whole figure and a key "
                         "that long is unreadable", HM_MAXLEV);
                return -1;
            }
            lab[nl++] = m->levels[k];
        }
    }
    int numeric = 1;
    for (int j = 0; j < nl && numeric; j++) {
        char *e;
        strtod(lab[j], &e);
        if (e == lab[j] || *e) numeric = 0;
    }
    qsort(lab, nl, sizeof(char *), numeric ? cmp_lab_num : cmp_lev_str);
    key->nlev = nl;
    key->idx = NULL;                       /* a key, not a per-row factor */
    key->levels = cp_xmalloc((size_t)nl * sizeof(char *));
    memcpy(key->levels, lab, (size_t)nl * sizeof(char *));
    for (int i = 0; i < n; i++) {
        if (ro[i].o->type != HM_HEATMAP || !ro[i].m->discrete) continue;
        Matrix *m = ro[i].m;
        int map[HM_MAXLEV];
        for (int k = 0; k < m->nlev; k++) {
            map[k] = 0;
            for (int j = 0; j < nl; j++)
                if (!strcmp(lab[j], m->levels[k])) { map[k] = j; break; }
        }
        for (long c = 0; c < (long)m->nr * m->nc; c++)
            if (!isnan(m->v[c])) m->v[c] = map[(int)m->v[c]];
        m->nlev = nl; m->levels = key->levels;
    }
    return 0;
}

/* One cell's fill: a level index into the discrete palette, or the shared
 * continuous ramp. NA is wheatmap's grey either way. */
static Col hm_cell_col(const Matrix *m, const Col *pal, const FillScale *fs,
                       double v, double dmin, double dmax) {
    if (isnan(v)) return fs->has_na ? fs->na : C_NA;
    if (m->discrete) {
        int k = (int)v;
        return k >= 0 && k < m->nlev ? pal[k] : C_NA;
    }
    return fill_map_value(fs, v, dmin, dmax);
}

/* The label bands falling BETWEEN placed objects, in points, keyed by the
 * boundary each sits on. Depends only on the normalized rects and the text
 * metrics -- never on the canvas size -- which is what lets auto-fit ask for
 * them before it has chosen one. */
static void gutter_bands(cairo_t *cr, const RObj *ro, int n,
                         double *atv, double *bandv, int *nv,
                         double *ath, double *bandh, int *nh) {
    *nv = 0; *nh = 0;
    for (int i = 0; i < n; i++) {
        const RObj *r = &ro[i];
        if (r->anchor < 0 || r->o->type == HM_LEGEND) continue;
        const RObj *a = &ro[r->anchor];
        PlaceKind pk = r->o->place.kind;
        int vert = pk == PL_BENEATH || pk == PL_TOP_OF;
        /* A boundary is sized by the widest band facing it from either side,
         * not by this one pair: in a 2x2 grid both columns cross the same
         * horizontal boundary, and the taller column's labels are the ones that
         * have to fit. Both sides count for the same reason -- the upper panel's
         * bottom labels and the lower panel's top labels share the gap. */
        double at, band;
        if (vert) {
            double hi = pk == PL_BENEATH ? a->b : r->b;               /* upper floor */
            double lo = pk == PL_BENEATH ? r->b + r->h : a->b + a->h; /* lower ceiling */
            double x0 = fmin(r->l, a->l), x1 = fmax(r->l + r->w, a->l + a->w);
            band = max_band_at(cr, ro, n, SIDE_BOTTOM, hi, x0, x1)
                 + max_band_at(cr, ro, n, SIDE_TOP, lo, x0, x1);
            at = hi;
        } else {
            double lf = pk == PL_RIGHT_OF ? a->l + a->w : r->l + r->w; /* left edge */
            double rt = pk == PL_RIGHT_OF ? r->l : a->l;               /* right edge */
            double y0 = fmin(r->b, a->b), y1 = fmax(r->b + r->h, a->b + a->h);
            band = max_band_at(cr, ro, n, SIDE_RIGHT, lf, y0, y1)
                 + max_band_at(cr, ro, n, SIDE_LEFT, rt, y0, y1);
            at = rt;
        }
        if (band <= 0) continue;
        /* two placements can cross one boundary; record it once */
        double *ats = vert ? atv : ath, *bands = vert ? bandv : bandh;
        int *cnt = vert ? nv : nh, seen = 0;
        for (int k = 0; k < *cnt; k++)
            if (fabs(ats[k] - at) < 1e-6) {
                if (band > bands[k]) bands[k] = band;
                seen = 1; break;
            }
        if (!seen) { ats[*cnt] = at; bands[(*cnt)++] = band; }
    }
}

int render_heatmap(const PlotSpec *spec, const char *out,
                   double w_pt, double h_pt, char *err) {
    RObj ro[MAX_HMOBJS];
    memset(ro, 0, sizeof ro);
    int n = spec->nhobjs;

    /* ---- load data & resolve placements sequentially ---- */
    for (int i = 0; i < n; i++) {
        const HMObj *o = &spec->hobjs[i];
        ro[i].o = o;
        if (o->type == HM_HEATMAP) {
            const char *path = o->data ? o->data : spec->data_path;
            DataFrame *df = df_read_csv(path, err);
            if (!df) return -1;
            if (!(ro[i].m = matrix_from_df(df, o->discrete, err))) return -1;
            /* Ward's linkage is Euclidean: it needs a distance between two
             * cells, and a category has none. Clustering the LEVEL INDICES
             * would be arithmetic on arbitrary labels -- "MUT" nearer "WT"
             * than "AMP" because of how they sort -- which is the kind of
             * confident wrong answer a reader cannot see. cluster=diagonal is
             * exempt: it matches column names to row names and computes no
             * distance at all. */
            if (ro[i].m->discrete && o->cluster != CL_NONE && o->cluster != CL_DIAGONAL) {
                snprintf(err, CP_ERRLEN, "cluster=%s needs numeric cells: this matrix is "
                         "categorical (%d levels: `%s`, ...), and there is no distance "
                         "between two categories to cluster on. Use cluster=none, "
                         "cluster=diagonal (columns follow the row names), or order the "
                         "rows in the file", cluster_word(o->cluster), ro[i].m->nlev,
                         ro[i].m->levels[0]);
                return -1;
            }
            ro[i].nr = ro[i].m->nr;
            ro[i].nc = ro[i].m->nc;
            /* a label side on a matrix with nothing to label drew nothing and
             * said nothing; cluster=diagonal errors on the same condition */
            if (o->rownames && !ro[i].m->rn) {
                snprintf(err, CP_ERRLEN, "rownames=%s: the matrix has no row names; "
                         "give it a first text column, or drop rownames=",
                         o->rownames == SIDE_LEFT ? "left" : "right");
                return -1;
            }
            ro[i].roword = identity(ro[i].nr);
            ro[i].coword = identity(ro[i].nc);
            if (o->cluster == CL_ROWS || o->cluster == CL_BOTH
                || o->cluster == CL_SYMMETRIC) {
                free(ro[i].roword);
                if (!(ro[i].rowclust = cluster_dim(ro[i].m, 0, &ro[i].roword, err))) return -1;
            }
            if (o->cluster == CL_COLS || o->cluster == CL_BOTH) {
                free(ro[i].coword);
                if (!(ro[i].colclust = cluster_dim(ro[i].m, 1, &ro[i].coword, err))) return -1;
            }
            /* One ordering on both axes: the rows carry it (clustered above for
             * symmetric, input order for diagonal) and the columns follow by
             * name, so related classes may group without losing the diagonal. */
            if (o->cluster == CL_DIAGONAL || o->cluster == CL_SYMMETRIC) {
                int *cw = diagonal_cols(ro[i].m, ro[i].roword, err);
                if (!cw) return -1;
                free(ro[i].coword);
                ro[i].coword = cw;
            }
        }

        /* anchor */
        RObj *a = NULL;
        const HPlace *pl = &o->place;
        ro[i].anchor = -1;
        if (pl->kind != PL_FULL) {
            if (pl->anchor) {
                int ai = find_obj(ro, i, pl->anchor);
                if (ai < 0) {
                    /* the usual way here: legend(right_of("m")) on a heatmap
                     * that was never given name="m" */
                    int nh = 0, hk = -1;
                    for (int k = 0; k < i; k++)
                        if (ro[k].o->type == HM_HEATMAP) { nh++; hk = k; }
                    if (nh == 1 && o->type == HM_LEGEND && !strcmp(ro[hk].o->name, "h1"))
                        snprintf(err, CP_ERRLEN, "unknown object `%s` in placement: the "
                                 "heatmap has no name= to anchor to; write "
                                 "heatmap(name=\"%s\", ...) and %s(\"%s\") here",
                                 pl->anchor, pl->anchor, place_word(pl->kind), pl->anchor);
                    else if (nh == 1 && o->type == HM_LEGEND)
                        snprintf(err, CP_ERRLEN, "unknown object `%s` in placement: the "
                                 "heatmap is named `%s`; write %s(\"%s\")",
                                 pl->anchor, ro[hk].o->name, place_word(pl->kind), ro[hk].o->name);
                    else
                        snprintf(err, CP_ERRLEN, "unknown object `%s` in placement; "
                                 "name the object with name=\"%s\" first", pl->anchor, pl->anchor);
                    return -1;
                }
                a = &ro[ai];
            } else if (i > 0) a = &ro[i - 1];
            else { snprintf(err, CP_ERRLEN, "first object cannot have a relative placement"); return -1; }
            ro[i].anchor = (int)(a - ro);
            /* One object per slot. A second top_of("m") landed on the first
             * and hid it, with both legends still drawn -- so a reader mapped
             * colours to the wrong key. Legends are margin chrome and stack
             * among themselves, so they are exempt. */
            if (o->type != HM_LEGEND)
                for (int k = 0; k < i; k++) {
                    if (ro[k].o->type == HM_LEGEND || ro[k].anchor != ro[i].anchor
                        || ro[k].o->place.kind != pl->kind) continue;
                    snprintf(err, CP_ERRLEN, "slot %s(%s) already taken by the %s `%s`; "
                             "anchor to %s(\"%s\") instead",
                             place_word(pl->kind), obj_ref(ro, a),
                             ro[k].o->type == HM_HEATMAP ? "heatmap"
                             : ro[k].o->type == HM_ANNOTATION ? "annotation" : "dendrogram",
                             obj_ref(ro, &ro[k]), place_word(pl->kind), obj_ref(ro, &ro[k]));
                    return -1;
                }
        }

        if (o->type == HM_ANNOTATION) {
            if (!a) {   /* PL_FULL: no anchor to size/orient against */
                snprintf(err, CP_ERRLEN, "annotation must be placed relative to "
                         "another object (top_of/beneath/left_of/right_of)");
                return -1;
            }
            DataFrame *df = df_read_csv(o->data, err);
            if (!df) return -1;
            if (df->ncol < 1) {
                snprintf(err, CP_ERRLEN, "annotation `%s` has no columns", o->data);
                return -1;
            }
            /* Which column colours the annotation was implicit -- the last
             * one -- which is silently wrong for a file that also carries a key
             * column, and gives no way to choose. column= names it explicitly;
             * the default is unchanged so existing specs still render. */
            const Column *col = &df->cols[df->ncol - 1];
            if (o->column) {
                col = df_col(df, o->column);
                if (!col) {
                    snprintf(err, CP_ERRLEN, "annotation `%s` has no column `%s`",
                             o->data, o->column);
                    return -1;
                }
            }
            ro[i].ann_n = df->nrow;
            ro[i].ann_horiz = pl->kind == PL_TOP_OF || pl->kind == PL_BENEATH;
            if (o->label_angle == 90 && !ro[i].ann_horiz) {
                snprintf(err, CP_ERRLEN, "annotation `%s`: label.angle=90 stands the "
                         "run labels of a horizontal band on end; a vertical band's "
                         "labels already run across", o->data);
                return -1;
            }
            if ((o->title_side == SIDE_LEFT || o->title_side == SIDE_RIGHT)
                && !ro[i].ann_horiz) {
                snprintf(err, CP_ERRLEN, "annotation `%s`: title.side=left/right "
                         "puts the title beside a horizontal band (top_of/beneath); "
                         "a vertical band takes top or bottom", o->data);
                return -1;
            }
            if ((o->title_side == SIDE_BOTTOM || o->title_angle == 90) && ro[i].ann_horiz) {
                snprintf(err, CP_ERRLEN, "annotation `%s`: title.side=\"bottom\" and "
                         "title.angle=90 stand a vertical band's title on end "
                         "(right_of/left_of); a horizontal band takes left or right",
                         o->data);
                return -1;
            }
            int need = ro[i].ann_horiz ? a->nc : a->nr;
            if (df->nrow != need) {
                snprintf(err, CP_ERRLEN, "annotation `%s` has %d values; anchor `%s` needs %d",
                        o->data, df->nrow, a->o->name, need);
                return -1;
            }
            /* Align by KEY when the file carries one: a first text column
             * that is not the colour column, against the heatmap's row (or
             * column) names -- as grammar-mode annotation() keys on its first
             * column. Every key matching reorders the values to the matrix;
             * none matching keeps the positional reading (the file may simply
             * list samples under other labels); a partial match is the one
             * case that is surely a mistake, so it errors on the first miss. */
            RObj *hm = chain_heatmap(ro, a);
            const Column *key = df->ncol > 1 && df->cols[0].type == COL_STR
                                && &df->cols[0] != col ? &df->cols[0] : NULL;
            char **names = hm ? (ro[i].ann_horiz ? hm->m->cn : hm->m->rn) : NULL;
            int nnames = hm ? (ro[i].ann_horiz ? hm->m->nc : hm->m->nr) : 0;
            int *perm = NULL;                   /* file row for each matrix index */
            if (key && names && nnames == need) {
                perm = cp_xmalloc(need * sizeof(int));
                int matched = 0;
                for (int r = 0; r < need; r++) {
                    perm[r] = -1;
                    for (int q = 0; q < df->nrow; q++)
                        if (!strcmp(key->str[q], names[r])) { perm[r] = q; matched++; break; }
                }
                if (matched == 0) { free(perm); perm = NULL; }
                else if (matched < need) {
                    const char *axis = ro[i].ann_horiz ? "column" : "row";
                    for (int q = 0; q < df->nrow; q++) {
                        int hit = 0;
                        for (int r = 0; r < need && !hit; r++) hit = !strcmp(key->str[q], names[r]);
                        if (!hit) {
                            snprintf(err, CP_ERRLEN, "annotation `%s`: key `%s` is not a %s "
                                     "name of heatmap `%s` (%d of %d keys match)",
                                     o->data, key->str[q], axis, hm->o->name, matched, need);
                            return -1;
                        }
                    }
                    for (int r = 0; r < need; r++)      /* all keys known: one is repeated */
                        if (perm[r] < 0) {
                            snprintf(err, CP_ERRLEN, "annotation `%s`: no row for %s `%s` of "
                                     "heatmap `%s` (a key is repeated)",
                                     o->data, axis, names[r], hm->o->name);
                            return -1;
                        }
                }
            }
            ro[i].ann_col = cp_xmalloc(df->nrow * sizeof(Col));
            ro[i].ann_name = col->name;
            if (col->type == COL_STR) {
                Factor *f = factor_make(df, col);
                if (perm) {                     /* levels keep file order; rows follow the matrix */
                    int *idx = cp_xmalloc(df->nrow * sizeof(int));
                    for (int r = 0; r < df->nrow; r++) idx[r] = f->idx[perm[r]];
                    free(f->idx); f->idx = idx;
                }
                if (o->has_limits) {
                    snprintf(err, CP_ERRLEN, "annotation `%s`: limits= pins a numeric "
                             "band's range, and `%s` is categorical", o->data, col->name);
                    return -1;
                }
                Col *pal = cp_xmalloc(f->nlev * sizeof(Col));
                if (annotation_palette(o, f, pal, err)) return -1;
                for (int r = 0; r < df->nrow; r++)
                    ro[i].ann_col[r] = f->idx[r] >= 0 ? pal[f->idx[r]] : C_NA;
                ro[i].ann_f = f; ro[i].ann_pal = pal;   /* for a discrete legend */
                ro[i].key_f = f; ro[i].key_pal = pal; ro[i].key_lab = f->levels;
            } else {
                double lo = 1e300, hi = -1e300;
                for (int r = 0; r < df->nrow; r++) {
                    if (isnan(col->num[r])) continue;
                    if (col->num[r] < lo) lo = col->num[r];
                    if (col->num[r] > hi) hi = col->num[r];
                }
                if (hi < lo) {   /* every value NA: no colorbar scale to build */
                    snprintf(err, CP_ERRLEN, "annotation `%s` has no finite values", o->data);
                    return -1;
                }
                if (o->has_limits) {            /* pinned domain; out-of-range squishes */
                    lo = o->lim_lo; hi = o->lim_hi;
                }
                FillScale vir;                  /* viridis unless palette=/values= */
                if (annotation_ramp(o, &vir, err)) return -1;
                for (int r = 0; r < df->nrow; r++) {
                    double v = col->num[perm ? perm[r] : r];
                    ro[i].ann_col[r] = isnan(v) ? C_NA : fill_map_value(&vir, v, lo, hi);
                }
                ro[i].ann_continuous = 1;           /* own colorbar scale */
                ro[i].ann_dmin = lo; ro[i].ann_dmax = hi; ro[i].ann_fill = vir;
            }
            if (o->label_data) {
                if (ro[i].ann_continuous) { snprintf(err, CP_ERRLEN, "labels=data needs a categorical annotation"); return -1; }
            }
            ro[i].nr = ro[i].ann_horiz ? 1 : ro[i].ann_n;
            ro[i].nc = ro[i].ann_horiz ? ro[i].ann_n : 1;
            /* inherit the heatmap's ordering (col order if the annotation
             * runs horizontally, row order if vertically) -- through a chain
             * of annotations too, so B right_of A right_of m follows the
             * clustering as A does. Only when the counts line up: an
             * annotation on a 1-column strip has one cell, not m's rows. */
            if (hm && nnames == ro[i].ann_n)
                ro[i].ann_ord = ro[i].ann_horiz ? hm->coword : hm->roword;
            if (!ro[i].ann_ord) ro[i].ann_ord = identity(ro[i].ann_n);
            free(perm);
        }
        if (o->type == HM_DENDROGRAM) {
            /* the tree and leaf order come from the heatmap the anchor sits
             * against, so heatmap | annotation | dendrogram is reachable by
             * anchoring to the annotation; its cells must line up with the
             * heatmap's leaves */
            RObj *hm = chain_heatmap(ro, a);
            int horiz = pl->kind == PL_TOP_OF || pl->kind == PL_BENEATH;
            if (!a || !hm) {
                snprintf(err, CP_ERRLEN, "dendrogram() must be placed relative to a heatmap "
                         "(or an annotation beside one)");
                return -1;
            }
            if (horiz ? a->nc != hm->nc : a->nr != hm->nr) {
                snprintf(err, CP_ERRLEN, "dendrogram(%s(\"%s\")): `%s` has %d %s, the heatmap "
                         "`%s` has %d; the leaves would not line up",
                         place_word(pl->kind), obj_ref(ro, a), obj_ref(ro, a),
                         horiz ? a->nc : a->nr, horiz ? "columns" : "rows",
                         hm->o->name, horiz ? hm->nc : hm->nr);
                return -1;
            }
            HClust *tree = horiz ? hm->colclust : hm->rowclust;
            if (!tree) {
                snprintf(err, CP_ERRLEN, "dendrogram() needs the heatmap `%s` clustered on that axis "
                             "(add cluster=%s)", hm->o->name, horiz ? "cols" : "rows");
                return -1;
            }
            ro[i].tree = tree;
            ro[i].nleaf = tree->n;
            ro[i].dir = pl->kind == PL_LEFT_OF ? DEND_LEFT
                      : pl->kind == PL_RIGHT_OF ? DEND_RIGHT
                      : pl->kind == PL_TOP_OF ? DEND_TOP : DEND_BENEATH;
            int *word = horiz ? hm->coword : hm->roword;
            ro[i].slot = cp_xmalloc(tree->n * sizeof(int));
            for (int s = 0; s < tree->n; s++) ro[i].slot[word[s]] = s;
            ro[i].nr = 1; ro[i].nc = 1;
        }
        if (o->type == HM_LEGEND) {
            ro[i].nr = 1; ro[i].nc = 1;
            ro[i].target = -1;
            /* anchor decides what the legend describes: a categorical
             * annotation -> discrete key; a numeric annotation -> its own
             * colorbar; a heatmap -> the shared fill colorbar */
            /* a bare legend() (no anchor named) does not key a band drawn
             * with show.legend=FALSE; it falls through to the heatmap */
            if (a && a->o->type == HM_ANNOTATION && a->o->gr_no_legend && !pl->anchor)
                a = NULL;
            if (a && a->o->type == HM_ANNOTATION && a->ann_f) {
                ro[i].target = (int)(a - ro); ro[i].leg_discrete = 1;
            } else if (a && a->o->type == HM_ANNOTATION && a->ann_continuous) {
                ro[i].target = (int)(a - ro);
            } else if (a && a->o->type == HM_HEATMAP) {
                ro[i].target = (int)(a - ro);
            } else {
                for (int k = 0; k < i; k++)
                    if (ro[k].o->type == HM_HEATMAP) { ro[i].target = k; break; }
            }
            if (ro[i].target < 0) {
                snprintf(err, CP_ERRLEN, "legend() found nothing to describe; place it relative to a "
                             "heatmap or an annotation");
                return -1;
            }
            /* A categorical heatmap's legend is a KEY, not a colourbar --
             * the same key an annotation gets, down the same code path. */
            if (ro[ro[i].target].o->type == HM_HEATMAP && ro[ro[i].target].m->discrete)
                ro[i].leg_discrete = 1;
            if ((o->leg_ncol || o->leg_nrow) && !ro[i].leg_discrete) {
                snprintf(err, CP_ERRLEN, "legend(ncol=/nrow=) shapes a discrete key; "
                         "a colourbar has no columns");
                return -1;
            }
            /* only the four side placements are emitted by the draw loops; a
             * full/default-placed legend would be measured but never drawn */
            if (pl->kind == PL_FULL) {
                snprintf(err, CP_ERRLEN, "legend() must be placed relative to an "
                         "object (right_of/left_of/top_of/beneath)");
                return -1;
            }
            /* rigid chrome placed in the margin; not a canvas rect */
            continue;
        }

        /* rect (wheatmap generator semantics) */
        double W, H;
        switch (pl->kind) {
        case PL_FULL:
            ro[i].l = 0; ro[i].b = 0; ro[i].w = 1; ro[i].h = 1;
            break;
        case PL_TOP_OF:
        case PL_BENEATH:
            H = pl->height >= 0 ? pl->height
              : o->type == HM_LEGEND ? a->h
              : o->type == HM_DENDROGRAM ? 0.2 * chain_heatmap(ro, a)->h
              : clampr((double)ro[i].nr / a->nr) * a->h;
            /* A vertical placement inherits the anchor's width, but width=
             * was still parsed -- so beneath(width=0.5) was accepted and
             * dropped. Honour it: it means a narrower panel below. */
            ro[i].l = a->l; ro[i].w = pl->width >= 0 ? pl->width : a->w;
            ro[i].h = H;
            ro[i].b = pl->kind == PL_TOP_OF ? a->b + a->h + pl->pad
                                            : a->b - pl->pad - H;
            break;
        case PL_RIGHT_OF:
        case PL_LEFT_OF:
            W = pl->width >= 0 ? pl->width
              : o->type == HM_LEGEND ? 0.05
              : o->type == HM_DENDROGRAM ? 0.2 * chain_heatmap(ro, a)->w
              : clampr((double)ro[i].nc / a->nc) * a->w;
            ro[i].b = a->b; ro[i].w = W;      /* and height= beside it */
            ro[i].h = pl->height >= 0 ? pl->height : a->h;
            ro[i].l = pl->kind == PL_RIGHT_OF ? a->l + a->w + pl->pad
                                              : a->l - pl->pad - W;
            break;
        }
    }

    /* ---- colsplit=/rowsplit= on a clustered axis: cluster within each block
     * (the split annotation is only known once placed, so the heatmap's
     * whole-axis ordering is redone here). The order is rewritten IN PLACE,
     * so every annotation sharing it follows; dendrograms are re-pointed. ---- */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (r->o->type != HM_HEATMAP) continue;
        for (int axis = 0; axis < 2; axis++) {       /* 0 = columns, 1 = rows */
            const char *ref = axis ? r->o->rowsplit : r->o->colsplit;
            ClusterMode cm = r->o->cluster;
            int clustered = axis ? (cm == CL_ROWS || cm == CL_BOTH)
                                 : (cm == CL_COLS || cm == CL_BOTH);
            if (!ref || !clustered) continue;
            int k = find_obj(ro, n, ref);
            RObj *a = k >= 0 ? &ro[k] : NULL;
            int ncell = axis ? r->m->nr : r->m->nc;
            if (!a || a->o->type != HM_ANNOTATION || !a->ann_f
                || a->ann_horiz == axis || a->ann_n != ncell)
                continue;                            /* the gap pass below says why */
            int *word = axis ? r->roword : r->coword;
            HClust *t = cluster_within(r->m, axis ? 0 : 1, a->ann_f->idx,
                                       a->ann_f->nlev, cp_xmalloc(ncell * sizeof(int)), err);
            if (!t) return -1;
            memcpy(word, t->order, ncell * sizeof(int));
            if (axis) r->rowclust = t; else r->colclust = t;
            for (int j = 0; j < n; j++) {            /* dendrograms on this axis */
                RObj *d = &ro[j];
                if (d->o->type != HM_DENDROGRAM || !d->tree) continue;
                int horiz = d->dir == DEND_TOP || d->dir == DEND_BENEATH;
                if (horiz == axis || chain_heatmap(ro, &ro[d->anchor]) != r) continue;
                d->tree = t;
                for (int s = 0; s < ncell; s++) d->slot[word[s]] = s;
            }
        }
    }

    /* ---- normalize bounding box into [0,1] (legends are margin chrome) ---- */
    double x0 = 1e300, x1 = -1e300, y0 = 1e300, y1 = -1e300;
    for (int i = 0; i < n; i++) {
        if (ro[i].o->type == HM_LEGEND) continue;
        if (ro[i].l < x0) x0 = ro[i].l;
        if (ro[i].l + ro[i].w > x1) x1 = ro[i].l + ro[i].w;
        if (ro[i].b < y0) y0 = ro[i].b;
        if (ro[i].b + ro[i].h > y1) y1 = ro[i].b + ro[i].h;
    }
    for (int i = 0; i < n; i++) {
        if (ro[i].o->type == HM_LEGEND) continue;
        ro[i].l = (ro[i].l - x0) / (x1 - x0);
        ro[i].w = ro[i].w / (x1 - x0);
        ro[i].b = (ro[i].b - y0) / (y1 - y0);
        ro[i].h = ro[i].h / (y1 - y0);
    }

    /* ---- shared fill scale range over all heatmaps ---- */
    double dmin = 1e300, dmax = -1e300;
    long ncells = 0;
    for (int i = 0; i < n; i++) {
        if (ro[i].o->type != HM_HEATMAP) continue;
        Matrix *m = ro[i].m;
        ncells += (long)m->nr * m->nc;
        for (long k = 0; k < (long)m->nr * m->nc; k++) {
            if (isnan(m->v[k])) continue;
            if (m->v[k] < dmin) dmin = m->v[k];
            if (m->v[k] > dmax) dmax = m->v[k];
        }
    }
    if (ncells > RASTER_MAX_CELLS) {
        snprintf(err, CP_ERRLEN, "matrix too large (%ld cells > %ld); downsample first", ncells, RASTER_MAX_CELLS);
        return -1;
    }
    if (dmin > dmax) { snprintf(err, CP_ERRLEN, "no finite values in matrix"); return -1; }
    /* scale_fill_*(limits=) pins the fill domain, so several figures (a
     * multi-page grid, say) share one ramp; out-of-range values squish to
     * the ends exactly as in grammar mode. The data scan above still runs,
     * so an all-NA matrix errors the same way, and the colourbar legend
     * reads dmin/dmax so it follows the pinned domain for free. */
    if (spec->fill.has_limits) { dmin = spec->fill.lim_lo; dmax = spec->fill.lim_hi; }

    /* ---- the discrete fill: one vocabulary and one palette for the figure ----
     *
     * Whether a matrix is categorical is only knowable once its file is read,
     * so the scale-vs-data pairing is checked here rather than in the parser:
     * a ramp over categories and a manual palette over measurements are both
     * refused, by name, instead of rendering something plausible. */
    Col hm_pal[HM_MAXLEV];
    Factor hm_key = {0, NULL, NULL};
    int ndisc = 0, ncont = 0, i_disc = -1, i_cont = -1;
    for (int i = 0; i < n; i++) {
        if (ro[i].o->type != HM_HEATMAP) continue;
        if (ro[i].m->discrete) { ndisc++; if (i_disc < 0) i_disc = i; }
        else { ncont++; if (i_cont < 0) i_cont = i; }
    }
    if (ndisc && ncont) {
        /* Two heatmaps share one fill scale here, and a figure cannot carry a
         * ramp and a key at once -- one of them would silently get the other's
         * colours. */
        snprintf(err, CP_ERRLEN, "heatmap `%s` is categorical and heatmap `%s` is numeric; "
                 "the heatmaps in one figure share a single fill scale, so they must be "
                 "the same kind. Give the numeric one categories, or read the categorical "
                 "one as numbers", ro[i_disc].o->name, ro[i_cont].o->name);
        return -1;
    }
    if (ndisc) {
        if (spec->has_fill) {
            snprintf(err, CP_ERRLEN, "scale_fill_gradient()/viridis()/... is a continuous "
                     "ramp and this matrix is categorical; colour the %d categories with "
                     "scale_fill_manual(values=c(\"%s\"=\"...\", ...)) or "
                     "scale_fill_brewer(palette=), or read the cells as numbers with "
                     "heatmap(discrete=FALSE)", ro[i_disc].m->nlev, ro[i_disc].m->levels[0]);
            return -1;
        }
        if (unify_levels(ro, n, &hm_key, err)) return -1;
        if (cp_discrete_palette(spec, hm_key.levels, hm_key.nlev, hm_pal, err)) return -1;
        char **hm_lab = cp_key_labels(spec, hm_key.levels, hm_key.nlev, err);
        if (!hm_lab) return -1;
        for (int i = 0; i < n; i++)
            if (ro[i].o->type == HM_HEATMAP) {
                ro[i].key_f = &hm_key; ro[i].key_pal = hm_pal; ro[i].key_lab = hm_lab;
            }
    } else if (spec->n_manual_labs) {
        snprintf(err, CP_ERRLEN, "scale_*_manual(labels=) renames the levels of a "
                 "categorical heatmap's key, and this matrix is numeric (a colourbar "
                 "has no levels to rename); read the cells as codes with "
                 "heatmap(discrete=TRUE), or drop labels=");
        return -1;
    } else if (spec->has_manual) {
        /* The old parser-level refusal, now that there is something to refuse
         * FOR: a manual palette is a discrete scale, and these cells are
         * measurements. */
        snprintf(err, CP_ERRLEN, "scale_*_manual()/scale_*_brewer() "
                 "is a discrete palette, and this matrix is numeric. Use "
                 "scale_fill_gradient()/gradient2()/viridis()/jet() for a ramp, or "
                 "heatmap(discrete=TRUE) to read the numbers as category codes");
        return -1;
    }

    /* ---- outer gtable: MEASURED chrome, canvas as the null cell ----
     * wheatmap's auto_margin: measure every outward-facing label and
     * reserve it as a page margin so nothing clips at the device edge.
     * Boundary test: a label reserves margin only when its object's edge
     * on that side sits at the normalized bbox boundary (0 or 1). */
    cairo_surface_t *msurf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
    cairo_t *cr = cairo_create(msurf);           /* scratch: measure chrome first */
    cairo_select_font_face(cr, cp_font_family, CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_font_extents_t fe;
    cairo_set_font_size(cr, SZ_AXIS_TEXT); cairo_font_extents(cr, &fe);
    double axH = fe.ascent + fe.descent;         /* tick/label line height */
    cairo_set_font_size(cr, SZ_TICK); cairo_font_extents(cr, &fe);
    double tickH = fe.ascent + fe.descent;       /* a row/column name line */
    cairo_set_font_size(cr, SZ_LEGEND_TEXT); cairo_font_extents(cr, &fe);
    double legH = fe.ascent + fe.descent;        /* a colour-bar label line */
    cairo_set_font_size(cr, SZ_BASE); cairo_font_extents(cr, &fe);
    double baseH = fe.ascent + fe.descent;       /* axis title line height */
    /* a legend title follows theme(legend.title=element_text(size=)), as in
     * plot mode; unset it is base_size */
    cairo_set_font_size(cr, SZ_LEGEND_TITLE); cairo_font_extents(cr, &fe);
    double ltH = fe.ascent + fe.descent;         /* legend title line height */
    g_leg_lab_h = legH;
    g_cbar_flat = spec->cbar_horiz;
    g_col_angle = spec->x_angle;
    cairo_set_font_size(cr, SZ_TITLE); cairo_font_extents(cr, &fe);
    double titleh = spec->lab_title ? fe.ascent + fe.descent : 0;

    double marL = MARGIN, marR = MARGIN, marT = MARGIN, marB = MARGIN;
    /* how far row/col name labels stick out on each side (pt). Legends on the
     * same side are then shifted OUTWARD past them (wheatmap's sibling-shift)
     * so a legend beside labelled rows clears the labels instead of overlapping. */
    double shiftL = 0, shiftR = 0, shiftT = 0, shiftB = 0;
    const double EPS = 1e-6;

    /* pass A: row/col name label extents (they sit against the heatmap edge) */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (r->o->type != HM_HEATMAP && r->o->type != HM_ANNOTATION) continue;
        double e;
        if ((e = label_band(cr, r, SIDE_RIGHT)) > 0 && fabs(r->l + r->w - 1) < EPS)
            shiftR = fmax(shiftR, e);
        if ((e = label_band(cr, r, SIDE_LEFT))  > 0 && fabs(r->l) < EPS)
            shiftL = fmax(shiftL, e);
        if ((e = label_band(cr, r, SIDE_BOTTOM)) > 0 && fabs(r->b) < EPS)
            shiftB = fmax(shiftB, e);
        e = label_band(cr, r, SIDE_TOP) + title_band(cr, r);
        if (e > 0 && fabs(r->b + r->h - 1) < EPS) shiftT = fmax(shiftT, e);
    }
    /* pass A2: in-situ annotation labels (labels=data) reserve outward margin,
     * like row names — a leader span plus the widest value label. */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (r->o->type != HM_ANNOTATION || !r->o->label_data || r->ann_horiz || !r->ann_f) continue;
        double wmax = 0;
        for (int k = 0; k < r->ann_f->nlev; k++) {
            double tw = text_w(cr, ANN_LAB_SZ(r->o), r->ann_f->levels[k]);
            if (tw > wmax) wmax = tw;
        }
        double e = ANN_LEAD + TXT_GAP + wmax;
        int right = r->o->place.kind != PL_LEFT_OF;
        if (right && fabs(r->l + r->w - 1) < EPS) shiftR = fmax(shiftR, e);
        if (!right && fabs(r->l) < EPS)           shiftL = fmax(shiftL, e);
    }
    marL = fmax(marL, MARGIN + shiftL);
    marR = fmax(marR, MARGIN + shiftR);
    marT = fmax(marT, MARGIN + shiftT);
    marB = fmax(marB, MARGIN + shiftB);

    /* pass B: legend footprints, reserved OUTSIDE any labels on the same side */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (r->o->type != HM_LEGEND) continue;
        PlaceKind pk = r->o->place.kind;
        const char *title = legend_title(spec, r, &ro[r->target]);
        double titleW = title ? text_w(cr, SZ_LEGEND_TITLE, title) : 0;
        double across;                       /* extent perpendicular to bar */
        if (r->leg_discrete) {
            const RObj *tg = &ro[r->target];
            across = fmax(cp_key_across_pt(cr, tg->key_lab, tg->key_f->nlev), titleW);
        } else {
            double lo, hi; const FillScale *fs;
            legend_scale(&ro[r->target], spec, dmin, dmax, &lo, &hi, &fs);
            double barW = cp_colourbar_across_pt_fs(cr, fs, lo, hi);
            r->leg_ovl = 0;
            if (pk == PL_BENEATH || pk == PL_TOP_OF)
                across = CBAR_THICK(0) + TICK_LEN + TXT_GAP + legH
                       + (title ? ltH + TXT_GAP : 0);                         /* height */
            else if (g_cbar_flat) {          /* flat side bar: its length + label overhang */
                double ovr;
                cp_colourbar_flat_overhang(cr, fs, lo, hi, &r->leg_ovl, &ovr);
                across = fmax(r->leg_ovl + CBAR_LEN(0) + ovr, titleW);
            } else across = fmax(barW, titleW);
        }
        r->leg_across = across;
        if (r->leg_discrete && (pk == PL_BENEATH || pk == PL_TOP_OF))
            continue;                        /* a flat key: sized once the width is known */
        double shift = pk == PL_RIGHT_OF ? shiftR : pk == PL_LEFT_OF ? shiftL
                     : pk == PL_BENEATH ? shiftB : shiftT;
        double ext = MARGIN + shift + HALF_LINE + across;
        if (pk == PL_RIGHT_OF) marR = fmax(marR, ext);
        else if (pk == PL_LEFT_OF) marL = fmax(marL, ext);
        else if (pk == PL_BENEATH) marB = fmax(marB, ext);
        else marT = fmax(marT, ext);
    }

    double titlegap = titleh ? HALF_LINE : 0;

    /* aspect= chooses the figure's proportions, so it has nothing to say when
     * both dimensions are already given. Refuse rather than accept and ignore
     * it -- a silently dropped option is the failure this codebase keeps
     * hunting. */
    for (int i = 0; i < n; i++)
        if (ro[i].o->type == HM_HEATMAP && ro[i].o->aspect > 0
            && w_pt > 0 && h_pt > 0) {
            snprintf(err, CP_ERRLEN, "aspect= sets the figure's proportions, so it "
                     "conflicts with a fully specified --size; give one or the "
                     "other (a partial --size such as 6x works with it)");
            return -1;
        }

    /* ---- auto-fit: fill any auto (0) size axis from content. The canvas is
     * sized so the primary heatmap's cells hit a target edge (>= a label line
     * when that side is labelled), then grown to full canvas via the heatmap's
     * normalized fraction, plus the measured margins. ---- */
    int w_auto = w_pt <= 0;         /* the width is ours to choose */
    int h_auto = h_pt <= 0;         /* ... and the height */
    if (w_pt <= 0 || h_pt <= 0) {
        RObj *hm = NULL;
        for (int i = 0; i < n; i++) if (ro[i].o->type == HM_HEATMAP) { hm = &ro[i]; break; }
        double aw = w_pt, ah = h_pt;
        int aspect_locked = 0;        /* aspect= already bounded aw/ah as a pair */
        double chrome_w_keep = 0, chrome_h_keep = 0;
        if (hm && hm->w > 0 && hm->h > 0) {
            int rowlab = hm->o->rownames && hm->m->rn, collab = hm->o->colnames && hm->m->cn;
            double cell_w = collab ? fmax(HM_CELL_BASE, tickH * 1.1) : HM_CELL_BASE;
            double cell_h = rowlab ? fmax(HM_CELL_BASE, tickH * 1.1) : HM_CELL_BASE;
            /* Inter-panel label gutters are a fixed text cost the canvas has
             * to carry. Counting them here, rather than after the canvas is
             * chosen, is what stops auto-fit demanding a --size it was asked to
             * work out for itself. */
            double gv[MAX_HMOBJS], gh[MAX_HMOBJS], ga[MAX_HMOBJS], gb[MAX_HMOBJS];
            int gnv, gnh;
            gutter_bands(cr, ro, n, ga, gv, &gnv, gb, gh, &gnh);
            double gut_h = 0, gut_w = 0;
            for (int k = 0; k < gnv; k++) gut_h += gv[k];
            for (int k = 0; k < gnh; k++) gut_w += gh[k];
            double body_w = hm->nc * cell_w / hm->w, chrome_w = marL + marR + gut_w;
            double body_h = hm->nr * cell_h / hm->h;
            double chrome_h = marT + titleh + titlegap + marB + gut_h;
            /* A cell pitch alone ignores how long the labels are, so a small
             * matrix with long names came out mostly text -- eight rows of
             * twenty characters put more ink in the margin than in the data.
             * Keep the cells at a majority of the figure by growing them when
             * the chrome would otherwise dominate. */
            const double BODY_SHARE = 0.55;
            double min_w = BODY_SHARE / (1 - BODY_SHARE) * chrome_w;
            double min_h = BODY_SHARE / (1 - BODY_SHARE) * chrome_h;
            if (body_w < min_w) body_w = min_w;
            if (body_h < min_h) body_h = min_h;
            aw = chrome_w + body_w;
            ah = chrome_h + body_h;
            /* A title is chrome too. Auto-fit sized the canvas from the cells
             * and their labels alone, so a title longer than the figure was
             * simply cut off -- and multi-panel figures need long titles,
             * because that is where the panel identities go. */
            /* aspect=: couple the two dimensions. The ratio is the MATRIX's,
             * not a cell's, so a non-square matrix under aspect=1 gets square
             * overall with oblong cells. Grow the short side rather than
             * shrinking the long one: the canvas is being chosen here, so
             * keeping the cells their natural size costs only paper.
             *
             * The [MIN,MAX] clamp below is per-axis and would break the
             * coupling, so the body is scaled as a unit to satisfy it and the
             * clamp is then skipped. */
            if (hm->o->aspect > 0 && body_w > 0 && body_h > 0) {
                double want = hm->o->aspect;          /* body w/h */
                if (body_w / body_h > want) body_h = body_w / want;
                else                        body_w = body_h * want;
                double up = fmax(1.0, fmax((HM_MIN_PT - chrome_w) / body_w,
                                           (HM_MIN_PT - chrome_h) / body_h));
                body_w *= up; body_h *= up;
                double dn = fmin(1.0, fmin((HM_MAX_PT - chrome_w) / body_w,
                                           (HM_MAX_PT - chrome_h) / body_h));
                body_w *= dn; body_h *= dn;
                aw = chrome_w + body_w;
                ah = chrome_h + body_h;
                chrome_w_keep = chrome_w; chrome_h_keep = chrome_h;
                aspect_locked = 1;
            }
            if (spec->lab_title) {
                double tw = text_w(cr, SZ_TITLE, spec->lab_title) + 2 * MARGIN;
                if (tw > aw) {
                    aw = tw;
                    /* A title wider than the figure sets the width. Under
                     * aspect= that would silently abandon the ratio -- the
                     * matrix just stretches -- so grow the height to match.
                     * The title wins on width; aspect still wins on shape. */
                    if (aspect_locked)
                        ah = chrome_h_keep + (aw - chrome_w_keep) / hm->o->aspect;
                }
            }
        } else {                                     /* no heatmap: sensible default */
            if (aw <= 0) aw = 6 * 72;
            if (ah <= 0) ah = 4 * 72;
        }
        if (aspect_locked && hm && (w_pt > 0 || h_pt > 0)) {
            /* A partial --size fixes one side; derive the other so the matrix
             * still comes out at the requested ratio. */
            double want = hm->o->aspect;
            if (w_pt > 0) h_pt = chrome_h_keep + (w_pt - chrome_w_keep) / want;
            else          w_pt = chrome_w_keep + (h_pt - chrome_h_keep) * want;
        }
        /* The side legends stack vertically, centred on the canvas; a stack
         * taller than the canvas wraps into further columns (below), but one
         * legend taller than the canvas cannot wrap, so grow the height to
         * hold the tallest. Under aspect= the ratio wins and it only warns. */
        if (h_pt <= 0 && !aspect_locked) {
            double need = legend_tallest_pt(ro, n, spec, ltH);
            double xt = spec->lab_x && *spec->lab_x ? baseH + HALF_LINE / 2 : 0;
            double around = marT + titleh + titlegap + marB + xt;
            if (need > 0 && need + around > ah) ah = need + around;
        }
        if (w_pt <= 0) w_pt = aspect_locked ? aw : fmin(HM_MAX_PT, fmax(HM_MIN_PT, aw));
        if (h_pt <= 0) h_pt = aspect_locked ? ah : fmin(HM_MAX_PT, fmax(HM_MIN_PT, ah));
    }

    /* ---- side labels that no longer sit at the canvas edge: a top band's
     * left title starts at the matrix's left edge, and a left_of row
     * annotation now hugs the matrix instead of being pushed out of the
     * title's way -- so the title may reach past the canvas edge. Reserve
     * what pokes out, once the canvas width is known. ---- */
    for (int side = 0; side < 2; side++) {         /* 0 = left, 1 = right */
        double cwe = w_pt - marL - marR
                   - (spec->lab_y && *spec->lab_y ? baseH + HALF_LINE / 2 : 0);
        double poke = 0;
        double *sh = side ? &shiftR : &shiftL, *mar = side ? &marR : &marL;
        for (int i = 0; i < n; i++) {
            const RObj *r = &ro[i];
            if (r->o->type != HM_HEATMAP && r->o->type != HM_ANNOTATION) continue;
            double e = label_band(cr, r, side ? SIDE_RIGHT : SIDE_LEFT);
            if (e <= 0) continue;
            double frac = side ? 1 - (r->l + r->w) : r->l;
            /* under a fixed --size the margin's growth shrinks the canvas,
             * and the room beside the object with it: solve for the shift
             * (an auto width grows instead, and the room holds) */
            double need = w_auto || frac >= 1 ? e - frac * cwe
                        : (e - frac * (cwe + *sh)) / (1 - frac);
            if (need > poke) poke = need;
        }
        if (poke > *sh + 1e-6) {
            double d = poke - *sh;
            *sh = poke; *mar += d;
            if (w_auto) w_pt += d;
        }
    }

    /* ---- side legends: wrap a stack taller than the canvas into columns,
     * ComplexHeatmap-style, rather than stretching the figure to the
     * stack's height. Legends fill a column in spec order and the next
     * column sits outward of it; the margin (and an auto width) grows by
     * the added columns. Five keys beside a 15-row heatmap used to need a
     * canvas 466pt tall, most of it white. ---- */
    {
        double xt = spec->lab_x && *spec->lab_x ? baseH + HALF_LINE / 2 : 0;
        double avail = h_pt - marT - titleh - titlegap - marB - xt;
        const double INTER = 2 * HALF_LINE, COLGAP = 2 * HALF_LINE;   /* pt */
        /* one side KEY taller than the canvas wraps within itself first,
         * column-major as ggplot2's guide_legend(ncol=) does; ncol=/nrow=
         * fix the shape. A 43-level key was one 741pt column on a 385pt
         * canvas, clipped. */
        for (int i = 0; i < n; i++) {
            RObj *r = &ro[i];
            PlaceKind pk = r->o->place.kind;
            if (r->o->type != HM_LEGEND || !r->leg_discrete
                || (pk != PL_RIGHT_OF && pk != PL_LEFT_OF)) continue;
            const RObj *tg = &ro[r->target];
            int nl = tg->key_f->nlev;
            const char *title = legend_title(spec, r, tg);
            double th = title ? ltH + TXT_GAP : 0;
            int k = r->o->leg_ncol ? r->o->leg_ncol
                  : r->o->leg_nrow ? (nl + r->o->leg_nrow - 1) / r->o->leg_nrow : 1;
            if (!r->o->leg_ncol && !r->o->leg_nrow
                && th + nl * LEG_GRID + (nl - 1) * LEG_GAP > avail) {
                int fit = (int)floor((avail - th + LEG_GAP) / (LEG_GRID + LEG_GAP));
                if (fit < 1) fit = 1;
                k = (nl + fit - 1) / fit;
            }
            if (k > nl) k = nl;
            if (k <= 1) continue;
            double wmax = 0;
            for (int q = 0; q < nl; q++) {
                double tw = text_w(cr, SZ_LEGEND_TEXT, tg->key_lab[q]);
                if (tw > wmax) wmax = tw;
            }
            double colw = LEG_GRID + TXT_GAP + wmax;
            /* under a fixed width a key may take at most half the figure:
             * past that it would squeeze the matrix to nothing, so keep
             * fewer columns and say it clips */
            if (!w_auto) {
                int kmax = (int)floor((0.5 * w_pt + 2 * HALF_LINE) / (colw + 2 * HALF_LINE));
                if (kmax < 1) kmax = 1;
                if (k > kmax) {
                    fprintf(stderr, "cinderplot: warning: the %d-level key needs %d "
                            "columns to fit the canvas height and %d fit half the "
                            "width; it is clipped -- give a larger --size\n",
                            nl, k, kmax);
                    k = kmax;
                }
            }
            if (k <= 1) continue;
            r->leg_kcols = k;
            r->leg_cellw = colw + 2 * HALF_LINE;
            double w = k * colw + (k - 1) * 2 * HALF_LINE;
            double tw = title ? text_w(cr, SZ_LEGEND_TITLE, title) : 0;
            r->leg_across = fmax(w, tw);
        }
        for (int pass = 0; pass < 2; pass++) {
            PlaceKind want = pass == 0 ? PL_RIGHT_OF : PL_LEFT_OF;
            double colw[MAX_HMOBJS] = {0}, colh = 0;
            int col = 0, any = 0;
            for (int i = 0; i < n; i++) {
                RObj *r = &ro[i];
                if (r->o->type != HM_LEGEND || r->o->place.kind != want) continue;
                const char *title = legend_title(spec, r, &ro[r->target]);
                double h = legend_block_h(r, &ro[r->target], title, ltH, 1.0);
                if (any && colh + INTER + h > avail) { col++; colh = 0; }
                colh += (colh > 0 ? INTER : 0) + h;
                if (r->leg_across > colw[col]) colw[col] = r->leg_across;
                r->leg_col = col; any = 1;
            }
            if (!any) continue;
            double off[MAX_HMOBJS], used = 0;
            for (int k = 0; k <= col; k++) {
                off[k] = used;
                used += colw[k] + (k < col ? COLGAP : 0);
            }
            for (int i = 0; i < n; i++)
                if (ro[i].o->type == HM_LEGEND && ro[i].o->place.kind == want)
                    ro[i].leg_colshift = off[ro[i].leg_col];
            double shift = pass == 0 ? shiftR : shiftL;
            double need = MARGIN + shift + HALF_LINE + used;
            double *mar = pass == 0 ? &marR : &marL;
            if (need > *mar) {
                if (w_auto) w_pt += need - *mar;   /* fixed --size: the panel narrows */
                *mar = need;
            }
        }
    }

    /* ---- flat discrete keys (legend(beneath()/top_of())): a swatch grid
     * as wide as the object it sits under, rows filled left to right, as
     * ComplexHeatmap lays a horizontal legend. A 225-level Cancer Type key
     * goes under the figure in a dozen rows instead of eleven columns
     * beside it. The column count needs the final width, so the grid is
     * sized here and the margin (and an auto height) grows by its rows. ---- */
    {
        double cwe = w_pt - marL - marR
                   - (spec->lab_y && *spec->lab_y ? baseH + HALF_LINE / 2 : 0);
        for (int i = 0; i < n; i++) {
            RObj *r = &ro[i];
            PlaceKind pk = r->o->place.kind;
            if (r->o->type != HM_LEGEND || !r->leg_discrete
                || (pk != PL_BENEATH && pk != PL_TOP_OF)) continue;
            const RObj *tg = &ro[r->target];
            int nl = tg->key_f->nlev;
            double wmax = 0;
            for (int k = 0; k < nl; k++) {
                double tw = text_w(cr, SZ_LEGEND_TEXT, tg->key_lab[k]);
                if (tw > wmax) wmax = tw;
            }
            double cellw = LEG_GRID + TXT_GAP + wmax + 2 * HALF_LINE;
            int ncol = r->o->leg_ncol ? r->o->leg_ncol
                     : r->o->leg_nrow ? (nl + r->o->leg_nrow - 1) / r->o->leg_nrow
                     : (int)floor((cwe * tg->w + 2 * HALF_LINE) / cellw);
            if (ncol < 1) ncol = 1;
            if (ncol > nl) ncol = nl;
            int rows = (nl + ncol - 1) / ncol;
            r->leg_kcols = ncol; r->leg_cellw = cellw;
            /* an ncol=/nrow= grid wider than the room to the canvas edge:
             * widen an auto canvas, warn under a fixed one */
            double gridw = ncol * cellw - 2 * HALF_LINE;
            double room = cwe * (1 - tg->l) + marR - MARGIN;
            if (gridw > room + 1e-6) {
                if (w_auto) { w_pt += gridw - room; cwe += gridw - room; }
                else fprintf(stderr, "cinderplot: warning: the %d-column key is %.0fpt "
                             "wide with %.0fpt to the edge; it is clipped -- give "
                             "fewer columns (ncol=/nrow=) or a wider --size\n",
                             ncol, gridw, room);
            }
            const char *title = legend_title(spec, r, tg);
            double hgt = (title ? ltH + TXT_GAP : 0)
                       + rows * LEG_GRID + (rows - 1) * LEG_GAP;
            double shift = pk == PL_BENEATH ? shiftB : shiftT;
            double need = MARGIN + shift + HALF_LINE + hgt;
            double *mar = pk == PL_BENEATH ? &marB : &marT;
            if (need > *mar) {
                if (h_auto) h_pt += need - *mar;   /* fixed --size: the panel shortens */
                *mar = need;
            }
        }
    }

    /* labs(y=) runs up the left edge, centred on the body; a title longer
     * than the canvas is tall overran both ends (and the start was clipped).
     * An auto canvas grows to hold it, the extra split above and below so the
     * body stays where it was; under --size it warns. */
    double ytitle_len = spec->lab_y && *spec->lab_y ? text_w(cr, SZ_BASE, spec->lab_y) : 0;
    double padT = 0, padB = 0;
    if (ytitle_len > 0 && ytitle_len + 2 * MARGIN > h_pt) {
        if (h_auto) {
            double d = ytitle_len + 2 * MARGIN - h_pt;
            padT = padB = d / 2;
            h_pt += d;
        } else
            fprintf(stderr, "cinderplot: warning: the y axis title \"%s\" is taller "
                    "than the %.1fin canvas and will be clipped; shorten it or give "
                    "a taller --size\n", spec->lab_y, h_pt / 72);
    }

    /* switch from the scratch measuring context to the real output surface */
    cairo_destroy(cr); cairo_surface_destroy(msurf);
    cairo_surface_t *surf = cp_surface_create(out, w_pt, h_pt);
    cr = cairo_create(surf);
    cairo_select_font_face(cr, cp_font_family, CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);

    /* labs(x=)/labs(y=) name the two axes. They ride inside the existing left
     * and bottom margins rather than getting rows of their own, because the
     * legend code addresses the canvas as T->nrow - 2 and shifting the grid
     * would silently move it. */
    double xtitle_h = spec->lab_x && *spec->lab_x ? baseH + HALF_LINE / 2 : 0;
    double ytitle_w = spec->lab_y && *spec->lab_y ? baseH + HALF_LINE / 2 : 0;

    /* Row names (or a legend) wider than a fixed --size left the body a
     * negative width: the canvas transform went singular ("cairo: invalid
     * matrix") and the stacked-panel warning fired with nonsense sizes.
     * As for the interior gutters below, the body keeps a floor share of each
     * axis, the margins give up the rest -- the labels then run off the edge
     * -- and stderr says what to widen. */
    {
        const double BODY_FLOOR = 0.15;
        double availw = w_pt - ytitle_w;
        double availh = h_pt - titleh - titlegap - xtitle_h;
        double needw = marL + marR, needh = marT + marB;
        double capw = (1 - BODY_FLOOR) * availw, caph = (1 - BODY_FLOOR) * availh;
        if (needw > capw || needh > caph) {
            fprintf(stderr, "cinderplot: warning: the row/column names and legends "
                    "around the heatmap want %.1fin of the %.1fin width and %.1fin "
                    "of the %.1fin height; the labels will run off the edge. Give "
                    "--size %.1fx%.1f or more, shorten the names, or drop them with "
                    "rownames=none / colnames=none\n",
                    needw / 72, w_pt / 72, needh / 72, h_pt / 72,
                    fmax(w_pt, (needw + 72) + ytitle_w) / 72,
                    fmax(h_pt, (needh + 72) + titleh + titlegap + xtitle_h) / 72);
            if (needw > capw) { double f = capw / needw; marL *= f; marR *= f; }
            if (needh > caph) { double f = caph / needh; marT *= f; marB *= f; }
        }
    }

    GTable *T = cp_xcalloc(1, sizeof(GTable));
    T->ncol = 3;
    T->colw[0] = upt(marL + ytitle_w);
    T->colw[1] = unull(1);
    T->colw[2] = upt(marR);
    T->nrow = 5;
    T->rowh[0] = upt(marT + padT);                 /* top auto-margin */
    T->rowh[1] = upt(titleh);
    T->rowh[2] = upt(titlegap);
    T->rowh[3] = unull(1);                         /* canvas */
    T->rowh[4] = upt(marB + xtitle_h + padB);
    const int CR = 3, CC = 1;                      /* canvas cell */

    /* final canvas cell size in pt, for pt->npc conversions inside it */
    double cw_pt = w_pt - marL - ytitle_w - marR;
    double ch_pt = h_pt - marT - titleh - titlegap - marB - xtitle_h - padT - padB;
#define PTX(pt) ((pt) / cw_pt)
#define PTY(pt) ((pt) / ch_pt)

    Grob *g;
    if (spec->lab_title) {
        g = gt_add(T, G_TEXT, 1, CC, 1, CC);
        g->str = spec->lab_title; g->size = SZ_TITLE; g->col = C_BLACK;
        g->tx = 0; g->ty = 1; g->hj = 0; g->va = V_TOP;
    }
    if (xtitle_h > 0) {          /* under the column labels, in the bottom margin */
        g = gt_add(T, G_TEXT, 4, CC, 4, CC);
        g->str = spec->lab_x; g->size = SZ_BASE; g->col = C_BLACK;
        g->tx = 0.5; g->ty = padB / (marB + xtitle_h + padB);
        g->hj = 0.5; g->va = V_BOTTOM;
    }
    if (ytitle_w > 0) {          /* rotated, left of the row labels */
        /* spans the full height: centred on the body when it fits there,
         * else slid to stay inside the canvas margins */
        g = gt_add(T, G_TEXT, 0, 0, 4, 0);
        g->str = spec->lab_y; g->size = SZ_BASE; g->col = C_BLACK; g->rot90 = 1;
        double cy = marT + padT + titleh + titlegap + ch_pt / 2;   /* from top */
        double half = ytitle_len / 2;
        if (cy - half < MARGIN) cy = MARGIN + half;
        if (cy + half > h_pt - MARGIN) cy = h_pt - MARGIN - half;
        if (ytitle_len + 2 * MARGIN > h_pt) cy = h_pt / 2;
        /* rot90 centres on tx, and this cell is marL wide plus the title, so
         * centre it within its own share or half the glyphs fall outside. */
        g->tx = (ytitle_w * 0.5) / (marL + ytitle_w); g->ty = 1 - cy / h_pt;
    }

    /* ---- interior gutters: label bands drawn BETWEEN two placed objects ----
     *
     * A placement anchors to the anchor's plot body, so beneath("a") puts the
     * next panel directly under a's cells -- and a's bottom column labels, drawn
     * outside that body, land on top of it. The page margins already reserve the
     * labels that face outward (pass A); these are the same labels facing inward,
     * and nothing reserved them.
     *
     * They cannot be reserved in rect space, because a rect unit is only worth a
     * fixed number of points once the layout is known. So take them out of the
     * canvas as fixed-point gutters and scale the rects into what remains, the
     * way the outer gtable already treats its margins. Each gutter is recorded at
     * the boundary it sits on; an object then shifts by every gutter at or below
     * it (or at or left of it). The transform maps [0,1] onto [0,1], so pass A's
     * boundary tests -- already done -- stay true. */
    {
        double bandv[MAX_HMOBJS], bandh[MAX_HMOBJS];   /* size, pt */
        double atv[MAX_HMOBJS], ath[MAX_HMOBJS];       /* boundary, normalized */
        int nv = 0, nh = 0;
        gutter_bands(cr, ro, n, atv, bandv, &nv, ath, bandh, &nh);
        double totv = 0, toth = 0;
        for (int k = 0; k < nv; k++) totv += bandv[k];
        for (int k = 0; k < nh; k++) toth += bandh[k];
        /* Labels wanting more room than exists is not a reason to refuse to
         * draw. Auto-fit has already grown the canvas for them and is capped at
         * 30in, so past that -- or under a --size too small -- the only honest
         * move is to give the panels a floor, let the gutters take the rest,
         * and say on stderr what had to give. A cramped figure is visibly
         * cramped; no figure at all is what breaks a pipeline.
         *
         * PANEL_FLOOR is the share of each axis the panels keep. Labels then
         * crowd each other rather than the panels vanishing. */
        const double PANEL_FLOOR = 0.15;
        double capv = (1 - PANEL_FLOOR) * ch_pt, caph = (1 - PANEL_FLOOR) * cw_pt;
        if (totv > capv || toth > caph) {
            fprintf(stderr, "cinderplot: warning: labels between stacked panels "
                    "want %.1fin wide and %.1fin tall of a %.1fx%.1fin figure; "
                    "they have been squeezed and may overlap. Give a larger "
                    "--size, or turn some off with rownames=none / colnames=none\n",
                    toth / 72, totv / 72, w_pt / 72, h_pt / 72);
            if (totv > capv) {
                double f = capv / totv;
                for (int k = 0; k < nv; k++) bandv[k] *= f;
                totv = capv;
            }
            if (toth > caph) {
                double f = caph / toth;
                for (int k = 0; k < nh; k++) bandh[k] *= f;
                toth = caph;
            }
        }
        if (nv || nh) {
            double sy = (ch_pt - totv) / ch_pt, sx = (cw_pt - toth) / cw_pt;
            const double GEPS = 1e-9;
            for (int i = 0; i < n; i++) {
                RObj *r = &ro[i];
                if (r->o->type == HM_LEGEND) continue;   /* margin chrome */
                double dy = 0, dx = 0;
                for (int k = 0; k < nv; k++) if (atv[k] <= r->b + GEPS) dy += bandv[k];
                for (int k = 0; k < nh; k++) if (ath[k] <= r->l + GEPS) dx += bandh[k];
                r->b = r->b * sy + PTY(dy); r->h *= sy;
                r->l = r->l * sx + PTX(dx); r->w *= sx;
            }
        }
    }

    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (r->o->type == HM_HEATMAP) {
            Matrix *m = r->m;
            if ((long)m->nr * m->nc > RASTER_MIN_CELLS) {
                /* raster: fill an ARGB image (one pixel per display cell)
                 * and embed it as a single grob */
                int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, m->nc);
                unsigned char *buf = cp_xmalloc((size_t)m->nr * stride);
                for (int rr = 0; rr < m->nr; rr++) {
                    uint32_t *row = (uint32_t *)(buf + (size_t)rr * stride);
                    for (int cc = 0; cc < m->nc; cc++) {
                        double v = m->v[(size_t)r->roword[rr] * m->nc + r->coword[cc]];
                        row[cc] = col_argb(hm_cell_col(m, hm_pal, &spec->fill, v, dmin, dmax));
                    }
                }
                g = gt_add(T, G_IMAGE, CR, CC, CR, CC);
                g->img = buf; g->img_w = m->nc; g->img_h = m->nr; g->clip = 1;
                g->x0 = r->l; g->x1 = r->l + r->w;
                g->y0 = r->b; g->y1 = r->b + r->h;
            } else {
                double cw = r->w / m->nc, chh = r->h / m->nr;
                for (int rr = 0; rr < m->nr; rr++)
                    for (int cc = 0; cc < m->nc; cc++) {
                        /* display slot (rr,cc) shows the clustered-order cell */
                        double v = m->v[(size_t)r->roword[rr] * m->nc + r->coword[cc]];
                        g = gt_add(T, G_RECT, CR, CC, CR, CC);
                        g->sub = 1;
                        g->col = hm_cell_col(m, hm_pal, &spec->fill, v, dmin, dmax);
                        g->x0 = r->l + cc * cw; g->x1 = g->x0 + cw;
                        g->y1 = r->b + r->h - rr * chh; g->y0 = g->y1 - chh;
                    }
            }
        } else if (r->o->type == HM_DENDROGRAM) {
            draw_dendro(T, CR, CC, r);
        } else if (r->o->type == HM_ANNOTATION) {
            if (r->ann_n > RASTER_MIN_CELLS) {
                /* raster: a 1xN (horizontal) or Nx1 (vertical) image, same
                 * engine as the heatmap body */
                int iw = r->ann_horiz ? r->ann_n : 1;
                int ih = r->ann_horiz ? 1 : r->ann_n;
                int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, iw);
                unsigned char *buf = cp_xmalloc((size_t)ih * stride);
                for (int k = 0; k < r->ann_n; k++) {
                    uint32_t px = col_argb(r->ann_col[r->ann_ord[k]]);
                    if (r->ann_horiz) ((uint32_t *)buf)[k] = px;   /* slot k -> column k */
                    else *(uint32_t *)(buf + (size_t)k * stride) = px;  /* slot 0 at top */
                }
                g = gt_add(T, G_IMAGE, CR, CC, CR, CC);
                g->img = buf; g->img_w = iw; g->img_h = ih; g->clip = 1;
                g->x0 = r->l; g->x1 = r->l + r->w;
                g->y0 = r->b; g->y1 = r->b + r->h;
            } else {
                /* one rect per RUN of equal colour, not per cell: a
                 * 2000-row bar in two blocks drew 2000 one-pixel paths and
                 * made a 1 MB SVG of two colours. Same picture, since grid=
                 * strokes its own separators. */
                for (int k = 0; k < r->ann_n; ) {
                    Col c = r->ann_col[r->ann_ord[k]];   /* inherited order */
                    int e = k + 1;
                    while (e < r->ann_n) {
                        Col d = r->ann_col[r->ann_ord[e]];
                        if (d.r != c.r || d.g != c.g || d.b != c.b || d.t != c.t) break;
                        e++;
                    }
                    g = gt_add(T, G_RECT, CR, CC, CR, CC);
                    g->sub = 1;
                    g->col = c;
                    if (r->ann_horiz) {
                        double cw = r->w / r->ann_n;
                        g->x0 = r->l + k * cw; g->x1 = r->l + e * cw;
                        g->y0 = r->b; g->y1 = r->b + r->h;
                    } else {
                        double chh = r->h / r->ann_n;
                        g->y1 = r->b + r->h - k * chh; g->y0 = r->b + r->h - e * chh;
                        g->x0 = r->l; g->x1 = r->l + r->w;
                    }
                    k = e;
                }
            }
            /* in-situ value labels: one per contiguous run, spread vertically and
             * joined to the run's true position by a colored bezier leader
             * (wheatmap's label.use.data). Vertical categorical strips only. */
            if (r->o->label_data && !r->ann_horiz && r->ann_f) {
                int right = r->o->place.kind != PL_LEFT_OF;
                double edge = right ? r->l + r->w : r->l;
                double txt_x = right ? edge + PTX(ANN_LEAD) : edge - PTX(ANN_LEAD);
                double *cy = cp_xmalloc(r->ann_n * sizeof(double));   /* run true centre (npc) */
                double *ty = cp_xmalloc(r->ann_n * sizeof(double));   /* spread label position */
                int *rlev = cp_xmalloc(r->ann_n * sizeof(int));
                int nrun = 0;
                for (int s = 0; s < r->ann_n; ) {
                    int lev = r->ann_f->idx[r->ann_ord[s]], e = s;
                    while (e + 1 < r->ann_n && r->ann_f->idx[r->ann_ord[e + 1]] == lev) e++;
                    cy[nrun] = r->b + r->h * (1.0 - (s + e + 1) / 2.0 / r->ann_n);
                    rlev[nrun] = lev; nrun++; s = e + 1;
                }
                spread_labels(cy, nrun, PTY(axH * 1.05 * ANN_LAB_SZ(r->o) / SZ_AXIS_TEXT), r->b, r->b + r->h, ty);
                for (int k = 0; k < nrun; k++) {
                    if (rlev[k] < 0) continue;                    /* NA run */
                    Col c = r->ann_pal[rlev[k]];
                    const int NB = 16;                            /* cubic bezier, horizontal
                        * tangents: P0,P1 at the strip edge, P2,P3 at the label */
                    double *px = cp_xmalloc(NB * sizeof(double)), *py = cp_xmalloc(NB * sizeof(double));
                    double ym = (cy[k] + ty[k]) / 2;
                    for (int j = 0; j < NB; j++) {
                        double u = 1.0 - (double)j / (NB - 1), tt = 1.0 - u;
                        double b0 = u*u*u, b1 = 3*u*u*tt, b2 = 3*u*tt*tt, b3 = tt*tt*tt;
                        px[j] = (b0 + b1) * edge + (b2 + b3) * txt_x;
                        py[j] = b0 * cy[k] + (b1 + b2) * ym + b3 * ty[k];
                    }
                    g = gt_add(T, G_POLYLINE, CR, CC, CR, CC);
                    g->n = NB; g->px = px; g->py = py; g->col = c; g->lw = lw_pt(0.5);
                    g = gt_add(T, G_TEXT, CR, CC, CR, CC);
                    g->str = r->ann_f->levels[rlev[k]]; g->size = ANN_LAB_SZ(r->o);
                    g->col = r->o->has_label_col ? r->o->label_col : c;
                    g->tx = right ? txt_x + PTX(TXT_GAP * 0.5) : txt_x - PTX(TXT_GAP * 0.5);
                    g->ty = ty[k]; g->hj = right ? 0 : 1; g->va = V_INKCENTER;
                }
                free(cy); free(ty); free(rlev);
            }
            /* the same on a horizontal band: one label per run, standing
             * outward and centred on the run, spread sideways by their real
             * widths where runs are too narrow to hold them (wheatmap's
             * WColorBarH(label.use.data=TRUE)) */
            if (r->o->label_data && r->ann_horiz && r->ann_f) {
                int up = r->o->place.kind != PL_BENEATH;
                double edge = up ? r->b + r->h : r->b;
                double txt_y = up ? edge + PTY(ANN_LEAD_H(r->o)) : edge - PTY(ANN_LEAD_H(r->o));
                double *cx = cp_xmalloc(r->ann_n * sizeof(double));   /* run centre (npc) */
                double *tw = cp_xmalloc(r->ann_n * sizeof(double));   /* label width (npc) */
                double *tx = cp_xmalloc(r->ann_n * sizeof(double));   /* spread position */
                int *rlev = cp_xmalloc(r->ann_n * sizeof(int));
                int nrun = 0;
                for (int s = 0; s < r->ann_n; ) {
                    int lev = r->ann_f->idx[r->ann_ord[s]], e = s;
                    while (e + 1 < r->ann_n && r->ann_f->idx[r->ann_ord[e + 1]] == lev) e++;
                    int s0 = s;
                    s = e + 1;
                    if (lev < 0) continue;                        /* NA run: no label */
                    cx[nrun] = r->l + r->w * (s0 + e + 1) / 2.0 / r->ann_n;
                    tw[nrun] = PTX(text_w(cr, ANN_LAB_SZ(r->o), r->ann_f->levels[lev]));
                    rlev[nrun] = lev; nrun++;
                }
                /* label.angle=90: each label is one text line wide. When the
                 * lines cannot sit side by side across the band, shrink them
                 * (down to 4pt, or label.min.size=) before spreading, so forty
                 * narrow runs read as forty labels rather than a fan of
                 * leaders. label.size= fixes the size instead: no shrinking,
                 * the labels spread on their leaders. */
                int rot = r->o->label_angle == 90;
                double fs0 = ANN_LAB_SZ(r->o), fs = fs0;
                double pad = rot ? TXT_GAP * 0.25 : TXT_GAP;
                if (rot && nrun > 0) {
                    cairo_font_extents_t fe;
                    cairo_set_font_size(cr, fs0);
                    cairo_font_extents(cr, &fe);
                    double lh = fe.ascent + fe.descent;
                    double room = r->w * cw_pt / nrun;     /* pt per run, on average */
                    if (!(r->o->label_size > 0) && lh + pad > room)
                        fs = fmax(r->o->label_min_size > 0 ? r->o->label_min_size : 4.0,
                                  fs0 * room / (lh + pad));
                    for (int k = 0; k < nrun; k++) tw[k] = PTX(lh * fs / fs0);
                }
                /* a fixed or floored size may need more room than the band:
                 * spread across the whole figure width, leaders fanning out */
                double slo = 0, shi = 1;
                if (r->o->label_size > 0 || r->o->label_min_size > 0) {
                    slo = -PTX(marL + ytitle_w - MARGIN); shi = 1 + PTX(marR - MARGIN);
                    double need = 0;
                    for (int k = 0; k < nrun; k++) need += tw[k] + (k ? PTX(pad) : 0);
                    if (need > shi - slo)
                        fprintf(stderr, "cinderplot: warning: %s: %d run labels at %.1fpt "
                                "need %.0fpt and the figure is %.0fpt wide; they overlap "
                                "-- give a wider --size or a smaller label.size=\n",
                                r->o->name ? r->o->name : "annotation", nrun, fs,
                                need * cw_pt, (shi - slo) * cw_pt);
                }
                spread_labels_w(cx, tw, nrun, PTX(pad), slo, shi, tx);
                for (int k = 0; k < nrun; k++) {
                    Col c = r->ann_pal[rlev[k]];
                    const int NB = 16;            /* cubic bezier, vertical tangents */
                    double *px = cp_xmalloc(NB * sizeof(double)), *py = cp_xmalloc(NB * sizeof(double));
                    double ym = (edge + txt_y) / 2;
                    for (int j = 0; j < NB; j++) {
                        double u = 1.0 - (double)j / (NB - 1), tt = 1.0 - u;
                        double b0 = u*u*u, b1 = 3*u*u*tt, b2 = 3*u*tt*tt, b3 = tt*tt*tt;
                        px[j] = (b0 + b1) * cx[k] + (b2 + b3) * tx[k];
                        py[j] = b0 * edge + (b1 + b2) * ym + b3 * txt_y;
                    }
                    g = gt_add(T, G_POLYLINE, CR, CC, CR, CC);
                    g->n = NB; g->px = px; g->py = py; g->col = c; g->lw = lw_pt(0.5);
                    g = gt_add(T, G_TEXT, CR, CC, CR, CC);
                    g->str = r->ann_f->levels[rlev[k]]; g->size = fs;
                    g->col = r->o->has_label_col ? r->o->label_col : c;
                    g->tx = tx[k];
                    g->ty = up ? txt_y + PTY(TXT_GAP * 0.5) : txt_y - PTY(TXT_GAP * 0.5);
                    if (rot) {     /* reads upward, running away from the band */
                        g->rot = 90; g->hj = up ? 0 : 1; g->va = V_INKCENTER;
                    } else { g->hj = 0.5; g->va = up ? V_BOTTOM : V_TOP; }
                }
                free(cx); free(tw); free(tx); free(rlev);
            }
        }
        /* HM_LEGEND is drawn separately, as rigid margin chrome, below */
    }

    /* title= on a placed object names that panel. It used to reach only
     * legend_title(), so on a heatmap or annotation it parsed and vanished --
     * the same silent drop labs(x=)/labs(y=) had. Drawn just above the object's
     * own box, which is where a facet strip or a patchwork ggtitle() sits. */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (!r->o->title || r->o->type == HM_LEGEND) continue;
        g = gt_add(T, G_TEXT, CR, CC, CR, CC);
        g->str = r->o->title; g->size = SZ_BASE; g->col = C_BLACK;
        if (title_side_of(r) == SIDE_BOTTOM || r->o->title_angle == 90) {
            /* on end, reading upward, centred on the thin vertical band: under
             * it its end meets the band's bottom edge, above it its start the
             * top edge (ComplexHeatmap's annotation_name_rot = 90) */
            int below = title_side_of(r) == SIDE_BOTTOM;
            g->size = SZ_AXTITLE(SZ_BASE);
            g->tx = r->l + r->w / 2;
            g->ty = below ? r->b - PTY(TXT_GAP) : r->b + r->h + PTY(TXT_GAP);
            g->hj = below ? 1 : 0; g->va = V_INKCENTER; g->rot = 90;
            continue;
        }
        if (title_side_of(r)) {
            /* beside the band, at the row-name size, so a stack of thin
             * bars stays as compact as wheatmap's label.side="l" */
            int left = title_side_of(r) == SIDE_LEFT;
            g->size = SZ_AXTITLE(SZ_BASE);
            g->tx = left ? r->l - PTX(TXT_GAP) : r->l + r->w + PTX(TXT_GAP);
            g->ty = r->b + r->h / 2;
            g->hj = left ? 1 : 0; g->va = V_INKCENTER;
            continue;
        }
        /* above a labelled top_of band, the title clears the run labels */
        g->tx = r->l;
        g->ty = r->b + r->h + PTY(HALF_LINE / 2 + label_band(cr, r, SIDE_TOP));
        g->hj = 0; g->va = V_BOTTOM;
    }

    /* grid=: stroke the separators BETWEEN cells, so a reader can trace a row
     * to its column on a near-white matrix (geom_tile(colour=) is the ggplot2
     * idea). Drawn over the fills -- vector rects or the raster image alike --
     * and before box=, so the frame stays on top. Dropped with a warning when
     * the cell pitch falls under 4pt: at that density even a 0.2-linewidth
     * stroke per cell out-inks the fills and the panel reads grey. */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (!r->o->grid) continue;
        if (r->o->type != HM_HEATMAP && r->o->type != HM_ANNOTATION) {
            snprintf(err, CP_ERRLEN, "grid= applies to heatmap() and annotation()");
            return -1;
        }
        int nrc, ncc;   /* display cell counts */
        if (r->o->type == HM_HEATMAP) { nrc = r->m->nr; ncc = r->m->nc; }
        else if (r->ann_horiz)        { nrc = 1; ncc = r->ann_n; }
        else                          { nrc = r->ann_n; ncc = 1; }
        double cwc = r->w * cw_pt / ncc, chc = r->h * ch_pt / nrc;   /* pitch, pt */
        if (cwc < 4 || chc < 4) {
            fprintf(stderr, "cinderplot: warning: grid= dropped: %dx%d cells "
                    "are %.1fx%.1fpt; under ~4pt the separators out-ink the "
                    "fills\n", nrc, ncc, cwc, chc);
            continue;
        }
        for (int k = 1; k < ncc; k++) {
            g = gt_add(T, G_LINE, CR, CC, CR, CC);
            g->col = r->o->grid_col; g->lw = lw_pt(0.2); g->snap = 1;
            g->x0 = g->x1 = r->l + k * (r->w / ncc);
            g->y0 = r->b; g->y1 = r->b + r->h;
        }
        for (int k = 1; k < nrc; k++) {
            g = gt_add(T, G_LINE, CR, CC, CR, CC);
            g->col = r->o->grid_col; g->lw = lw_pt(0.2); g->snap = 1;
            g->y0 = g->y1 = r->b + k * (r->h / nrc);
            g->x0 = r->l; g->x1 = r->l + r->w;
        }
    }

    /* colsplit=/rowsplit=: a gap at every change of an annotation's level,
     * painted in the background colour over the heatmap and every band that
     * shares its columns (or rows). The gap covers the edges of the two
     * cells beside it rather than moving them -- wheatmap's WRect overlay --
     * so every other object keeps its alignment for free. */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (r->o->type != HM_HEATMAP) continue;
        for (int axis = 0; axis < 2; axis++) {     /* 0 = columns, 1 = rows */
            const char *ref = axis ? r->o->rowsplit : r->o->colsplit;
            if (!ref) continue;
            const char *opt = axis ? "rowsplit" : "colsplit";
            int k = find_obj(ro, n, ref);
            RObj *a = k >= 0 ? &ro[k] : NULL;
            if (!a || a->o->type != HM_ANNOTATION) {
                snprintf(err, CP_ERRLEN, "%s=\"%s\": no annotation of that name "
                         "(name= or its column)", opt, ref);
                return -1;
            }
            int ncell = axis ? r->m->nr : r->m->nc;
            if (!a->ann_f || a->ann_horiz == axis || chain_heatmap(ro, a) != r
                || a->ann_n != ncell) {
                snprintf(err, CP_ERRLEN, "%s=\"%s\" needs a categorical annotation "
                         "placed %s heatmap `%s`, one value per %s", opt, ref,
                         axis ? "left_of/right_of" : "top_of/beneath",
                         r->o->name, axis ? "row" : "column");
                return -1;
            }
            double gap = r->o->gap > 0 ? r->o->gap : 2.0;   /* pt */
            int nruns = 1, *seen = cp_xmalloc(a->ann_f->nlev * sizeof(int));
            memset(seen, 0, a->ann_f->nlev * sizeof(int));
            int split_runs = 0;
            for (int d = 0; d < ncell; d++) {
                int lev = a->ann_f->idx[a->ann_ord[d]];
                if (d > 0 && lev != a->ann_f->idx[a->ann_ord[d - 1]]) nruns++;
                if (lev >= 0 && (d == 0 || lev != a->ann_f->idx[a->ann_ord[d - 1]])) {
                    if (seen[lev]) split_runs = 1;
                    seen[lev] = 1;
                }
                if (d == 0 || lev == a->ann_f->idx[a->ann_ord[d - 1]]) continue;
                /* the boundary before display slot d, across the stack */
                for (int j = 0; j < n; j++) {
                    RObj *o2 = &ro[j];
                    if (o2->o->type != HM_HEATMAP && o2->o->type != HM_ANNOTATION)
                        continue;
                    if (axis ? (fabs(o2->b - r->b) > 1e-9 || fabs(o2->h - r->h) > 1e-9)
                             : (fabs(o2->l - r->l) > 1e-9 || fabs(o2->w - r->w) > 1e-9))
                        continue;
                    g = gt_add(T, G_RECT, CR, CC, CR, CC);
                    g->sub = 1; g->col = C_WHITE; g->clip = 1;
                    if (axis) {
                        double y = r->b + r->h - d * (r->h / ncell);
                        g->y0 = y - PTY(gap / 2); g->y1 = y + PTY(gap / 2);
                        g->x0 = o2->l; g->x1 = o2->l + o2->w;
                    } else {
                        double x = r->l + d * (r->w / ncell);
                        g->x0 = x - PTX(gap / 2); g->x1 = x + PTX(gap / 2);
                        g->y0 = o2->b; g->y1 = o2->b + o2->h;
                    }
                }
            }
            if (split_runs)
                fprintf(stderr, "cinderplot: warning: %s=\"%s\": a level falls in "
                        "more than one run (%d runs for %d levels); order the %s "
                        "by it (cluster=none) for one block per level\n", opt, ref,
                        nruns, a->ann_f->nlev, axis ? "rows" : "columns");
            free(seen);
        }
    }

    /* box=: frame the cells, and only the cells -- the rect is the matrix body,
     * so row/column names stay outside it. Drawn after every object so a frame
     * sits on top of its own cells rather than under a later neighbour's. */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (!r->o->box) continue;
        if (r->o->type != HM_HEATMAP && r->o->type != HM_ANNOTATION) {
            snprintf(err, CP_ERRLEN, "box= applies to heatmap() and annotation()");
            return -1;
        }
        g = gt_add(T, G_RECT, CR, CC, CR, CC);
        g->sub = 1; g->stroke = 1; g->lw = lw_pt(0.5) * cp_line_scale; g->clip = 1;
        g->col = r->o->box_col;
        g->x0 = r->l; g->x1 = r->l + r->w;
        g->y0 = r->b; g->y1 = r->b + r->h;
    }

    /* labels= on a heatmap: print each cell's value -- the confusion-matrix /
     * parameter-grid staple (geom_tile() + geom_text(aes(label=))). One font
     * size for the whole matrix, shrunk until the widest label fits its cell,
     * and black/white text chosen per cell against the fill's luminance so a
     * number stays readable on both ends of the ramp. Under 4pt of text the
     * numbers are decoration, not data: dropped with a warning, as grid=
     * does. labels= used to be consumed only by annotation(), so on a
     * heatmap it parsed and silently vanished -- the silent-drop class. */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (r->o->type != HM_HEATMAP || !r->o->label_data) continue;
        Matrix *m = r->m;
        double cwc = r->w * cw_pt / m->nc, chc = r->h * ch_pt / m->nr;
        char buf[64];
        double maxw = 0;                  /* widest label at SZ_AXIS_TEXT */
        for (int rr = 0; rr < m->nr; rr++)
            for (int cc = 0; cc < m->nc; cc++) {
                double v = m->v[(size_t)r->roword[rr] * m->nc + r->coword[cc]];
                if (isnan(v)) continue;
                double tw = text_w(cr, SZ_AXIS_TEXT, cell_text(m, r->o->label_fmt, v, buf, sizeof buf));
                if (tw > maxw) maxw = tw;
            }
        if (maxw <= 0) continue;          /* all-NA matrix */
        double sz = SZ_AXIS_TEXT;         /* font metrics scale linearly */
        if (maxw > 0.9 * cwc) sz *= 0.9 * cwc / maxw;
        if (axH * sz / SZ_AXIS_TEXT > 0.8 * chc) sz = 0.8 * chc * SZ_AXIS_TEXT / axH;
        if (sz < 4) {
            fprintf(stderr, "cinderplot: warning: labels= dropped: %dx%d cells "
                    "of %.1fx%.1fpt leave under 4pt of text; enlarge --size "
                    "or drop labels=\n", m->nr, m->nc, cwc, chc);
            continue;
        }
        for (int rr = 0; rr < m->nr; rr++)
            for (int cc = 0; cc < m->nc; cc++) {
                double v = m->v[(size_t)r->roword[rr] * m->nc + r->coword[cc]];
                if (isnan(v)) continue;   /* as geom_text() skips NA labels */
                const char *lab = cell_text(m, r->o->label_fmt, v, buf, sizeof buf);
                Col f = hm_cell_col(m, hm_pal, &spec->fill, v, dmin, dmax);
                double lum = 0.299 * f.r + 0.587 * f.g + 0.114 * f.b;
                Col dark = {0.1, 0.1, 0.1, 0};
                g = gt_add(T, G_TEXT, CR, CC, CR, CC);
                g->str = cp_xstrdup(lab); g->size = sz;
                g->col = lum < 0.5 ? C_WHITE : dark;
                g->tx = r->l + (cc + 0.5) * (r->w / m->nc);
                g->ty = r->b + r->h - (rr + 0.5) * (r->h / m->nr);
                g->hj = 0.5; g->va = V_INKCENTER;
            }
    }

    /* highlight(): a bounding box on one named cell — the reader-visible
     * "this is the picked cell". Cells are addressed by row/column NAME (not
     * display position) so clustering cannot silently move the box off the
     * intended cell; an unknown name errors rather than drawing nothing. */
    for (int k2 = 0; k2 < spec->nhls; k2++) {
        const CellHighlight *hl = &spec->hls[k2];
        int ti = -1;
        if (hl->target) {
            ti = find_obj(ro, n, hl->target);
            if (ti < 0 || ro[ti].o->type != HM_HEATMAP) {
                snprintf(err, CP_ERRLEN, "highlight(name=\"%s\"): no heatmap "
                         "of that name", hl->target);
                return -1;
            }
        } else {
            int cnt = 0;
            for (int i = 0; i < n; i++)
                if (ro[i].o->type == HM_HEATMAP) { ti = i; cnt++; }
            if (cnt != 1) {
                snprintf(err, CP_ERRLEN, "highlight(): %d heatmaps in the "
                         "figure; say which with name=", cnt);
                return -1;
            }
        }
        RObj *r = &ro[ti];
        Matrix *m = r->m;
        if (!m->rn || !m->cn) {
            snprintf(err, CP_ERRLEN, "highlight(): the matrix has no "
                     "row/column names to address a cell by");
            return -1;
        }
        if (hl->nrows) {                     /* the block form: one outline */
            int r0 = m->nr, r1 = -1, c0 = m->nc, c1 = -1;
            for (int q = 0; q < hl->nrows + hl->ncols; q++) {
                int isr = q < hl->nrows;
                const char *nm = isr ? hl->rows[q] : hl->cols[q - hl->nrows];
                int nn = isr ? m->nr : m->nc, kk = -1;
                for (int k = 0; k < nn; k++)
                    if (!strcmp(isr ? m->rn[k] : m->cn[k], nm)) { kk = k; break; }
                if (kk < 0) {
                    snprintf(err, CP_ERRLEN, "highlight(%s=): `%s` is not a %s name of "
                             "the heatmap", isr ? "rows" : "cols", nm, isr ? "row" : "column");
                    return -1;
                }
                const int *ord = isr ? r->roword : r->coword;
                for (int k = 0; k < nn; k++)
                    if (ord[k] == kk) {              /* its display slot */
                        if (isr) { if (k < r0) r0 = k; if (k > r1) r1 = k; }
                        else { if (k < c0) c0 = k; if (k > c1) c1 = k; }
                        break;
                    }
            }
            g = gt_add(T, G_RECT, CR, CC, CR, CC);
            g->sub = 1; g->stroke = 1; g->clip = 1;
            g->lw = lw_pt(hl->lw > 0 ? hl->lw : 1);
            g->col = hl->color;
            g->x0 = r->l + c0 * (r->w / m->nc); g->x1 = r->l + (c1 + 1) * (r->w / m->nc);
            g->y1 = r->b + r->h - r0 * (r->h / m->nr);
            g->y0 = r->b + r->h - (r1 + 1) * (r->h / m->nr);
            continue;
        }
        int kr = -1, kc = -1;
        for (int k = 0; k < m->nr; k++)
            if (!strcmp(m->rn[k], hl->row)) { kr = k; break; }
        if (kr < 0) {
            snprintf(err, CP_ERRLEN, "highlight(): `%s` is not a row name "
                     "of the heatmap", hl->row);
            return -1;
        }
        for (int k = 0; k < m->nc; k++)
            if (!strcmp(m->cn[k], hl->col)) { kc = k; break; }
        if (kc < 0) {
            snprintf(err, CP_ERRLEN, "highlight(): `%s` is not a column name "
                     "of the heatmap", hl->col);
            return -1;
        }
        int rr = -1, cc = -1;               /* display slot of the named cell */
        for (int k = 0; k < m->nr; k++) if (r->roword[k] == kr) { rr = k; break; }
        for (int k = 0; k < m->nc; k++) if (r->coword[k] == kc) { cc = k; break; }
        g = gt_add(T, G_RECT, CR, CC, CR, CC);
        g->sub = 1; g->stroke = 1; g->lw = lw_pt(hl->lw > 0 ? hl->lw : 1); g->clip = 1;
        g->col = hl->color;
        g->x0 = r->l + cc * (r->w / m->nc); g->x1 = g->x0 + r->w / m->nc;
        g->y1 = r->b + r->h - rr * (r->h / m->nr); g->y0 = g->y1 - r->h / m->nr;
    }

    /* ---- rigid legends: vertical legends STACK in their side margin,
     * centred as a group on the canvas; horizontal legends centre on
     * the target (ComplexHeatmap-style legend packing) ---- */
    for (int pass = 0; pass < 2; pass++) {          /* right side, then left */
        PlaceKind want = pass == 0 ? PL_RIGHT_OF : PL_LEFT_OF;
        double shift = pass == 0 ? shiftR : shiftL;
        /* one centred stack per column (the packing above chose them) */
        for (int col = 0; col < MAX_HMOBJS; col++) {
            int idx[MAX_HMOBJS], ni = 0;
            for (int i = 0; i < n; i++)
                if (ro[i].o->type == HM_LEGEND && ro[i].o->place.kind == want
                    && ro[i].leg_col == col) idx[ni++] = i;
            if (!ni) break;
            double heights[MAX_HMOBJS], total = 0, inter = PTY(2 * HALF_LINE);
            for (int j = 0; j < ni; j++) {
                RObj *r = &ro[idx[j]];
                const char *title = legend_title(spec, r, &ro[r->target]);
                heights[j] = legend_block_h(r, &ro[r->target], title, ltH, ch_pt);
                total += heights[j];
            }
            total += (ni - 1) * inter;
            if (total > 1 + 1e-9)
                /* only a single legend taller than the canvas gets here: a
                 * fixed --size, the auto-fit ceiling, or aspect= */
                fprintf(stderr, "cinderplot: warning: a %s legend is %.0fpt "
                        "tall on a %.0fpt canvas; it is clipped -- give a "
                        "taller --size\n", pass == 0 ? "right_of" : "left_of",
                        total * ch_pt, ch_pt);
            double top = 0.5 + total / 2;               /* top of the stack */
            for (int j = 0; j < ni; j++) {
                RObj *r = &ro[idx[j]];
                const char *title = legend_title(spec, r, &ro[r->target]);
                draw_one_legend(T, r, &ro[r->target], spec, dmin, dmax, title,
                                ltH, cw_pt, ch_pt, top, shift + r->leg_colshift);
                top -= heights[j] + inter;
            }
        }
    }
    for (int i = 0; i < n; i++) {                    /* horizontal legends */
        RObj *r = &ro[i];
        if (r->o->type != HM_LEGEND) continue;
        PlaceKind pk = r->o->place.kind;
        if (pk != PL_BENEATH && pk != PL_TOP_OF) continue;
        const char *title = legend_title(spec, r, &ro[r->target]);
        draw_one_legend(T, r, &ro[r->target], spec, dmin, dmax, title,
                        ltH, cw_pt, ch_pt, 0, pk == PL_BENEATH ? shiftB : shiftT);
    }

    /* ---- row/col name labels (into the reserved margins) ---- */
    for (int i = 0; i < n; i++) {
        RObj *r = &ro[i];
        if (r->o->type != HM_HEATMAP) continue;
        Matrix *m = r->m;
        if (r->o->rownames && m->rn) {
            double chh = r->h / m->nr;
            int right = r->o->rownames == SIDE_RIGHT;
            for (int rr = 0; rr < m->nr; rr++) {
                double yc = r->b + r->h - (rr + 0.5) * chh;
                g = gt_add(T, G_TEXT, CR, CC, CR, CC);
                g->str = m->rn[r->roword[rr]];       /* data name at this slot */
                g->size = SZ_TICK; g->col = C_BLACK;
                g->tx = right ? r->l + r->w + PTX(TXT_GAP) : r->l - PTX(TXT_GAP);
                g->ty = yc; g->hj = right ? 0 : 1; g->va = V_INKCENTER;
            }
        }
        if (r->o->colnames && m->cn) {
            double cw = r->w / m->nc;
            int bottom = r->o->colnames == SIDE_BOTTOM;
            for (int cc = 0; cc < m->nc; cc++) {
                const char *s = m->cn[r->coword[cc]];
                double adv = text_w(cr, SZ_TICK, s);
                double xc = r->l + (cc + 0.5) * cw;
                g = gt_add(T, G_TEXT, CR, CC, CR, CC);
                g->str = s; g->size = SZ_TICK; g->col = C_BLACK;
                if (g_col_angle >= 0 && g_col_angle < 90) {
                    /* scale_x_discrete(angle=): the name leans at the angle
                     * with its inner end on the column (ggplot2's hjust=1 under
                     * axis.text.x angle=); 0 lays it flat, centred. The rotated
                     * text is centred on its line, so the anchor steps out by
                     * the line's half-height share to keep the gap clear. */
                    double a = g_col_angle * M_PI / 180;
                    double dy = PTY(TXT_GAP + tickH / 2 * cos(a));
                    g->tx = xc; g->rot = g_col_angle;
                    if (g_col_angle == 0) {
                        g->hj = 0.5; g->va = bottom ? V_TOP : V_BOTTOM;
                        g->ty = bottom ? r->b - PTY(TXT_GAP) : r->b + r->h + PTY(TXT_GAP);
                    } else {
                        g->hj = bottom ? 1 : 0;
                        g->ty = bottom ? r->b - dy : r->b + r->h + dy;
                    }
                    (void)adv;
                    continue;
                }
                g->rot90 = 1;
                /* rot90 centres the text on ty; push its centre a half-length
                 * plus the gap past the heatmap edge so it hangs clear */
                g->tx = xc;
                g->ty = bottom ? r->b - PTY(TXT_GAP + adv / 2)
                               : r->b + r->h + PTY(TXT_GAP + adv / 2);
            }
        }
    }

    gt_resolve(T, 0, 0, w_pt, h_pt);
    gt_render(T, cr);

    cairo_status_t st = cairo_status(cr);   /* a label cairo rejected (not UTF-8) poisons cr;
                                             * every later call was a no-op and the figure blank */
    cairo_destroy(cr);
    if (st == CAIRO_STATUS_SUCCESS) st = cp_surface_emit(surf, out);
    cairo_surface_destroy(surf);
    if (st != CAIRO_STATUS_SUCCESS) {
        snprintf(err, CP_ERRLEN, "cairo: %s", cairo_status_to_string(st));
        return -1;
    }
    return 0;
}
