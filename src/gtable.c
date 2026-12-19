/* gtable.c — the layout engine: fixed/null units, one-pass resolver,
 * grobs positioned in npc coordinates within cell spans. */
#include "cinderplot.h"
#include <cairo-pdf.h>
#include <cairo-svg.h>
#if CAIRO_HAS_TEE_SURFACE
#include <cairo-tee.h>    /* --tight SVG: draw and measure at once */
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>   /* strcasecmp */

static double g_dpi = 96;                       /* PNG raster resolution */
void cp_set_dpi(double dpi) { if (dpi > 0) g_dpi = dpi; }
/* --transparent: no white ground under the figure. ggplot2 paints its
 * plot.background white and R's svg() a white rect, so that is the default;
 * a transparent SVG vanished on a dark-themed viewer (black text on black). */
static int g_transparent = 0;
void cp_set_transparent(int on) { g_transparent = on; }

/* ---- --editable-svg: text as <text>, not glyph outlines -------------------
 * Cairo's SVG surface always vectorises glyphs, which is portable but not
 * editable; svglite exists for the same reason on the R side. Under the
 * flag, every string that would be shown is RECORDED here instead — its
 * baseline start, size, colour, and the full CTM (so rotated labels carry
 * one matrix() transform) — and injected as <text> elements before </svg>
 * once Cairo has written the file. One element per label, a single x/y at
 * the baseline: the property downstream tools choke on is per-glyph dx/dy
 * lists, and none can occur by construction. */
static int svg_text_on = 0;
/* One entry per image PAINTED onto an SVG surface, in draw order: 1 = the
 * image is a cell grid wanting nearest-neighbour edges, 0 = a smooth-scaled
 * layer (rasterised points). Cairo 1.18's SVG backend drops the
 * CAIRO_FILTER_NEAREST hint entirely — no image-rendering attribute — so
 * viewers bilinearly smear a 25-px-wide heatmap body across its cells.
 * cp_surface_emit stamps `image-rendering:pixelated` (with the
 * optimizeSpeed fallback older renderers keep) onto exactly the <image>
 * elements that asked for nearest, matching by draw order. */
static unsigned char *svg_imgs; static int nsvg_imgs, csvg_imgs;
static int g_tight, g_tight_svg;     /* --tight; and the page it records is SVG */
static double g_tb[4] = {1e300, 1e300, -1e300, -1e300};   /* editable text's box */
void cp_set_tight(int on) { g_tight = on; }
static void svg_note_image(cairo_t *cr, int nearest) {
    cairo_surface_type_t ty = cairo_surface_get_type(cairo_get_target(cr));
    if (ty != CAIRO_SURFACE_TYPE_SVG
        && !((ty == CAIRO_SURFACE_TYPE_RECORDING || ty == CAIRO_SURFACE_TYPE_TEE)
             && g_tight_svg))
        return;
    if (nsvg_imgs == csvg_imgs) {
        csvg_imgs = csvg_imgs ? 2 * csvg_imgs : 16;
        svg_imgs = cp_xrealloc(svg_imgs, csvg_imgs);
    }
    svg_imgs[nsvg_imgs++] = (unsigned char)nearest;
}
typedef struct { double x, y, size, m[6], hj, adv; int has_m, bold; Col col; char *str; } SvgTxt;
static int g_txt_bold;   /* the G_TEXT being shown is bold (venn set titles) */
/* the G_TEXT being shown wants its hjust written as text-anchor (a geom_text
 * label): 0.5 or 1, else 0. The x a <text> carries is the start cairo's
 * metrics give; a viewer that sets the label in another font (a narrower
 * Arial stand-in) then ends a right-aligned label short of its anchor. With
 * text-anchor the viewer aligns it with its own font. */
static double g_txt_hj;
static SvgTxt *svgt; static int nsvgt, csvgt;
void cp_set_svg_text(int on) { svg_text_on = on; }

/* record the string if the flag is on (caller then skips cairo); the colour
 * is read back off the current source, so no call site needs plumbing */
static int svg_show(cairo_t *cr, double x, double y, double size, const char *s) {
    if (!svg_text_on) return 0;
    cairo_matrix_t m; cairo_get_matrix(cr, &m);
    double r, gg, b, a2;
    if (cairo_pattern_get_rgba(cairo_get_source(cr), &r, &gg, &b, &a2)
        != CAIRO_STATUS_SUCCESS) r = gg = b = 0;
    if (nsvgt == csvgt) {
        csvgt = csvgt ? 2 * csvgt : 64;
        svgt = cp_xrealloc(svgt, csvgt * sizeof *svgt);
    }
    if (g_tight) {          /* the label is not drawn: its box joins the ink */
        /* the whole advance box from the origin, ascent to descent: a
         * viewer's own font (real Arial vs cairo's) may set the ink a
         * fraction of a point outside cairo's glyph box */
        cairo_text_extents_t e; cairo_font_extents_t fe;
        cairo_text_extents(cr, s, &e);
        cairo_font_extents(cr, &fe);
        double l = x + fmin(0, e.x_bearing), r = x + fmax(e.x_advance, e.x_bearing + e.width);
        double t = y - fmax(fe.ascent, -e.y_bearing), b = y + fmax(fe.descent, e.y_bearing + e.height);
        double cx[4] = {l, r, l, r};
        double cy[4] = {t, t, b, b};
        for (int k = 0; k < 4; k++) {
            double dx = cx[k], dy = cy[k];
            cairo_user_to_device(cr, &dx, &dy);
            if (dx < g_tb[0]) g_tb[0] = dx;
            if (dy < g_tb[1]) g_tb[1] = dy;
            if (dx > g_tb[2]) g_tb[2] = dx;
            if (dy > g_tb[3]) g_tb[3] = dy;
        }
    }
    SvgTxt *t = &svgt[nsvgt++];
    t->x = x; t->y = y; t->size = size;
    t->has_m = !(m.xx == 1 && m.yx == 0 && m.xy == 0 && m.yy == 1
                 && m.x0 == 0 && m.y0 == 0);
    /* cos(90 deg) arrives as 6e-17; snap it so the matrix() reads clean
     * for anyone hand-editing the file */
    double mm[6] = { m.xx, m.yx, m.xy, m.yy, m.x0, m.y0 };
    for (int i = 0; i < 6; i++) t->m[i] = fabs(mm[i]) < 1e-12 ? 0 : mm[i];
    t->col.r = r; t->col.g = gg; t->col.b = b; t->col.t = 0;
    t->bold = g_txt_bold;
    t->hj = g_txt_hj; t->adv = 0;
    if (t->hj > 0) {
        cairo_text_extents_t ae;
        cairo_text_extents(cr, s, &ae);
        t->adv = ae.x_advance;
    }
    t->str = cp_xstrdup(s);
    return 1;
}

static void svg_xml_escape(FILE *f, const char *s) {
    for (; *s; s++)
        if (*s == '&') fputs("&amp;", f);
        else if (*s == '<') fputs("&lt;", f);
        else if (*s == '>') fputs("&gt;", f);
        else if ((unsigned char)*s < 0x20 && *s != '\t' && *s != '\n' && *s != '\r')
            fputs("\xEF\xBF\xBD", f);     /* a control byte is not XML; U+FFFD marks it */
        else fputc(*s, f);
}

/* stamp image-rendering onto the nth <image> elements that wanted nearest */
static int svg_stamp_images(const char *out) {
    FILE *f = fopen(out, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = cp_xmalloc(n + 1);
    if (fread(buf, 1, n, f) != (size_t)n) { fclose(f); free(buf); return -1; }
    fclose(f);
    buf[n] = 0;
    f = fopen(out, "wb");
    if (!f) { free(buf); return -1; }
    const char *p = buf;
    int idx = 0;
    for (;;) {
        const char *im = strstr(p, "<image ");
        if (!im) break;
        fwrite(p, 1, im - p + 7, f);   /* through "<image " */
        if (idx < nsvg_imgs && svg_imgs[idx])
            fputs("style=\"image-rendering:optimizeSpeed;"
                  "image-rendering:pixelated\" ", f);
        idx++;
        p = im + 7;
    }
    fputs(p, f);
    fclose(f);
    free(buf);
    return 0;
}

/* rewrite the finished SVG with the recorded labels ahead of </svg> */
static int svg_inject_text(const char *out) {
    FILE *f = fopen(out, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = cp_xmalloc(n + 1);
    if (fread(buf, 1, n, f) != (size_t)n) { fclose(f); free(buf); return -1; }
    fclose(f);
    buf[n] = 0;
    char *tail = strstr(buf, "</svg>");
    if (!tail) { free(buf); return -1; }
    f = fopen(out, "wb");
    if (!f) { free(buf); return -1; }
    fwrite(buf, 1, tail - buf, f);
    extern const char *cp_font_family;
    for (int i = 0; i < nsvgt; i++) {
        SvgTxt *t = &svgt[i];
        /* the anchor point itself (start + hjust x advance) with
         * text-anchor, so the alignment survives the viewer's font */
        const char *anc = t->hj == 1 ? "end" : t->hj == 0.5 ? "middle" : NULL;
        fprintf(f, "<text x=\"%.2f\" y=\"%.2f\" font-family=\"%s\" "
                "font-size=\"%.2f\" fill=\"#%02x%02x%02x\"",
                anc ? t->x + t->hj * t->adv : t->x, t->y, cp_font_family, t->size,
                (int)(t->col.r * 255 + 0.5), (int)(t->col.g * 255 + 0.5),
                (int)(t->col.b * 255 + 0.5));
        if (t->bold) fputs(" font-weight=\"bold\"", f);
        if (anc) fprintf(f, " text-anchor=\"%s\"", anc);
        if (t->has_m)
            fprintf(f, " transform=\"matrix(%g %g %g %g %g %g)\"",
                    t->m[0], t->m[1], t->m[2], t->m[3], t->m[4], t->m[5]);
        fputc('>', f);
        svg_xml_escape(f, t->str);
        fputs("</text>\n", f);
    }
    fputs(tail, f);
    fclose(f);
    free(buf);
    return 0;
}

/* SVG and PDF are rendered into memory and written by cp_surface_emit only
 * once the whole render succeeded. Cairo's file surfaces open the target at
 * creation, so a failure part-way (a track whose data file is missing, read
 * after the surface was opened; a label cairo rejects) used to leave the
 * previous output truncated to 0 bytes with the error printed beside it. */
typedef struct { unsigned char *p; size_t n, cap; } OutBuf;
static OutBuf g_out;
static cairo_status_t outbuf_write(void *closure, const unsigned char *data, unsigned int len) {
    OutBuf *b = closure;
    if (b->n + len > b->cap) {
        size_t nc = b->cap ? b->cap : (size_t)1 << 16;
        while (nc < b->n + len) nc *= 2;
        unsigned char *np = realloc(b->p, nc);
        if (!np) return CAIRO_STATUS_NO_MEMORY;
        b->p = np; b->cap = nc;
    }
    memcpy(b->p + b->n, data, len); b->n += len;
    return CAIRO_STATUS_SUCCESS;
}

static cairo_surface_t *surface_create_page(const char *out, double w_pt, double h_pt);
#if CAIRO_HAS_TEE_SURFACE
static cairo_surface_t *g_tee_page, *g_tee_rec;   /* --tight SVG: drawn and measured */
#endif
/* the ink box of a --tight recording, editable labels included; 0 = empty */
static int tight_box(cairo_surface_t *rec, double b[4]) {
    double x, y, w, h;
    cairo_recording_surface_ink_extents(rec, &x, &y, &w, &h);
    b[0] = x; b[1] = y; b[2] = x + w; b[3] = y + h;
    if (!(w > 0 && h > 0)) { b[0] = b[1] = 1e300; b[2] = b[3] = -1e300; }
    if (g_tb[2] > g_tb[0]) {                   /* editable labels, never drawn */
        if (g_tb[0] < b[0]) b[0] = g_tb[0];
        if (g_tb[1] < b[1]) b[1] = g_tb[1];
        if (g_tb[2] > b[2]) b[2] = g_tb[2];
        if (g_tb[3] > b[3]) b[3] = g_tb[3];
    }
    /* whole points, rounded outward: the crop never cuts into a glyph */
    b[0] = floor(b[0]); b[1] = floor(b[1]); b[2] = ceil(b[2]); b[3] = ceil(b[3]);
    return b[2] > b[0] && b[3] > b[1];
}
#if CAIRO_HAS_TEE_SURFACE
/* crop a written SVG to the box: its width, height and viewBox */
static int svg_set_viewbox(const char *out, const double b[4]) {
    FILE *f = fopen(out, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = cp_xmalloc(n + 1);
    if (fread(buf, 1, n, f) != (size_t)n) { fclose(f); free(buf); return -1; }
    fclose(f);
    buf[n] = 0;
    char *tag = strstr(buf, "<svg "), *end = tag ? strchr(tag, '>') : NULL;
    if (!end) { free(buf); return -1; }
    f = fopen(out, "wb");
    if (!f) { free(buf); return -1; }
    fwrite(buf, 1, tag - buf, f);
    /* keep the namespaces; replace the size attributes */
    fputs("<svg", f);
    for (const char *a = tag + 4; a < end;) {
        while (a < end && *a == ' ') a++;
        const char *q = a;
        while (q < end && *q != '=') q++;
        if (q >= end) break;
        const char *v1 = strchr(q, '"'), *v2 = v1 ? strchr(v1 + 1, '"') : NULL;
        if (!v2 || v2 > end) break;
        size_t kl = (size_t)(q - a);
        int size_attr = (kl == 5 && !strncmp(a, "width", 5)) || (kl == 6 && !strncmp(a, "height", 6))
                     || (kl == 7 && !strncmp(a, "viewBox", 7));
        if (!size_attr) { fputc(' ', f); fwrite(a, 1, v2 + 1 - a, f); }
        a = v2 + 1;
    }
    fprintf(f, " width=\"%.2f\" height=\"%.2f\" viewBox=\"%.2f %.2f %.2f %.2f\"",
            b[2] - b[0], b[3] - b[1], b[0], b[1], b[2] - b[0], b[3] - b[1]);
    fputs(end, f);
    fclose(f);
    free(buf);
    return 0;
}
#endif
/* --tight: lay out at the asked size but draw into a recording; emit crops
 * the page to the ink (and the editable labels' boxes) and replays it */
cairo_surface_t *cp_surface_create(const char *out, double w_pt, double h_pt) {
    if (g_tight) {
        const char *dot = strrchr(out, '.');
        g_tight_svg = dot && strcasecmp(dot, ".svg") == 0;
        cairo_rectangle_t ext = {0, 0, w_pt, h_pt};
        cairo_surface_t *rec = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, &ext);
#if CAIRO_HAS_TEE_SURFACE
        /* an SVG is drawn as usual and cropped by its viewBox, so the file
         * keeps plain editable elements; the recording only measures */
        if (g_tight_svg) {
            cairo_surface_t *page = surface_create_page(out, w_pt, h_pt);
            cairo_surface_t *tee = cairo_tee_surface_create(page);
            cairo_tee_surface_add(tee, rec);
            g_tee_page = page; g_tee_rec = rec;
            return tee;
        }
#endif
        return rec;
    }
    return surface_create_page(out, w_pt, h_pt);
}
static cairo_surface_t *surface_create_page(const char *out, double w_pt, double h_pt) {
    g_out.n = 0;                                /* one live file surface per run */
    const char *dot = strrchr(out, '.');
    if (dot && strcasecmp(dot, ".svg") == 0) {
        cairo_surface_t *s = cairo_svg_surface_create_for_stream(outbuf_write, &g_out,
                                                                 w_pt, h_pt);
        if (!g_transparent) {                   /* a white canvas rect, first in the file */
            cairo_t *bg = cairo_create(s);
            cairo_set_source_rgb(bg, 1, 1, 1); cairo_paint(bg); cairo_destroy(bg);
        }
        return s;
    }
    if (dot && strcasecmp(dot, ".png") == 0) {
        double sc = g_dpi / 72.0;               /* points -> pixels */
        int w = (int)(w_pt * sc + 0.5), h = (int)(h_pt * sc + 0.5);   /* round */
        cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        cairo_surface_set_device_scale(s, sc, sc);   /* keep drawing in points */
        if (!g_transparent) {                   /* opaque white ground, like ggsave */
            cairo_t *bg = cairo_create(s);
            cairo_set_source_rgb(bg, 1, 1, 1); cairo_paint(bg); cairo_destroy(bg);
        }
        return s;
    }
    return cairo_pdf_surface_create_for_stream(outbuf_write, &g_out, w_pt, h_pt);
}

cairo_status_t cp_surface_emit(cairo_surface_t *surf, const char *out) {
#if CAIRO_HAS_TEE_SURFACE
    if (cairo_surface_get_type(surf) == CAIRO_SURFACE_TYPE_TEE && g_tee_page) {
        /* measure, then write the page; the tee itself (the caller's
         * surface) is never finished or destroyed here */
        double b[4];
        cairo_surface_flush(surf);
        int ok = tight_box(g_tee_rec, b);
        cairo_surface_t *page = g_tee_page;
        g_tee_page = NULL;
        cairo_status_t st = cp_surface_emit(page, out);
        /* drop only the references taken here; the caller destroys surf */
        cairo_surface_destroy(page);
        cairo_surface_destroy(g_tee_rec);
        g_tee_rec = NULL;
        if (st == CAIRO_STATUS_SUCCESS && ok && svg_set_viewbox(out, b))
            return CAIRO_STATUS_WRITE_ERROR;
        return st;
    }
#endif
    if (cairo_surface_get_type(surf) == CAIRO_SURFACE_TYPE_RECORDING) {
        double bx[4];
        if (!tight_box(surf, bx)) return CAIRO_STATUS_INVALID_SIZE;
        double x0 = bx[0], y0 = bx[1], x1 = bx[2], y1 = bx[3];
        cairo_surface_t *page = surface_create_page(out, x1 - x0, y1 - y0);
        cairo_t *c = cairo_create(page);
        cairo_set_source_surface(c, surf, -x0, -y0);
        cairo_paint(c);
        cairo_destroy(c);                       /* surf stays the caller's to destroy */
        for (int i = 0; i < nsvgt; i++) {      /* the labels move with the page */
            SvgTxt *t = &svgt[i];
            if (t->has_m) { t->m[4] -= x0; t->m[5] -= y0; }
            else { t->x -= x0; t->y -= y0; }
        }
        cairo_status_t st = cairo_surface_status(page);
        if (st == CAIRO_STATUS_SUCCESS) st = cp_surface_emit(page, out);
        cairo_surface_destroy(page);
        return st;
    }
    if (cairo_surface_get_type(surf) == CAIRO_SURFACE_TYPE_IMAGE) {
        cairo_surface_flush(surf);
        return cairo_surface_write_to_png(surf, out);
    }
    cairo_surface_finish(surf);
    cairo_status_t st = cairo_surface_status(surf);
    if (st == CAIRO_STATUS_SUCCESS) {              /* the render is good: now touch the file */
        FILE *f = fopen(out, "wb");
        if (!f || (g_out.n && fwrite(g_out.p, 1, g_out.n, f) != g_out.n) || fclose(f) != 0)
            return CAIRO_STATUS_WRITE_ERROR;
    }
    if (st == CAIRO_STATUS_SUCCESS && nsvg_imgs
        && cairo_surface_get_type(surf) == CAIRO_SURFACE_TYPE_SVG
        && svg_stamp_images(out))
        fputs("cinderplot: warning: could not stamp image-rendering on the "
              "svg; the heatmap body may look blurry in viewers\n", stderr);
    if (st == CAIRO_STATUS_SUCCESS && svg_text_on && nsvgt
        && cairo_surface_get_type(surf) == CAIRO_SURFACE_TYPE_SVG
        && svg_inject_text(out)) {
        fputs("cinderplot: warning: --editable-svg could not rewrite the "
              "file; labels are missing\n", stderr);
    }
    return st;
}

static void set_col(cairo_t *cr, Col c) {
    if (c.t > 0) cairo_set_source_rgba(cr, c.r, c.g, c.b, 1 - c.t);
    else cairo_set_source_rgb(cr, c.r, c.g, c.b);
}


/* Layer colour honouring an alpha= mapping; alpha 0 means "unset", i.e. opaque,
 * so grobs that never set it behave exactly as before. */
static void set_col_a(cairo_t *cr, Col c, double a) {
    double o = (a > 0 && a < 1 ? a : 1) * (1 - c.t);   /* a colour's own alpha too */
    if (o < 1) cairo_set_source_rgba(cr, c.r, c.g, c.b, o);
    else cairo_set_source_rgb(cr, c.r, c.g, c.b);
}

/* linetype=: ggplot2's "dashed" and "dotted", scaled to the stroke width so
 * they stay legible at any line width. */
static void set_dash(cairo_t *cr, int dash, double lw) {
    double d2[2];
    /* 3.. are the rest of ggplot2's linetype_pal(), as R's hex dash
     * strings in units of the line width: "22", "42", "1343", "73", "2262" */
    static const char *const hexd[] = { "22", "42", "1343", "73", "2262" };
    if (dash == 1) { d2[0] = 4 * lw; d2[1] = 4 * lw; cairo_set_dash(cr, d2, 2, 0); }
    else if (dash == 2) { d2[0] = lw; d2[1] = 2 * lw; cairo_set_dash(cr, d2, 2, 0); }
    else if (dash >= 3 && dash < 3 + (int)(sizeof hexd / sizeof *hexd)) {
        const char *h = hexd[dash - 3];
        double d4[4]; int nd = 0;
        for (; *h && nd < 4; h++) d4[nd++] = (*h - '0') * lw;
        cairo_set_dash(cr, d4, nd, 0);
    }
    else cairo_set_dash(cr, NULL, 0, 0);
}

/* An axis label of the form "10^k" renders "10" full size then a smaller,
 * raised exponent. cp_label_w measures the rendered advance (used for both
 * centring and y-axis width reservation); draw_label draws it left-anchored
 * at baseline (bx, by). Plain labels (no '^') pass straight through. */
#define SUP_SCALE 0.72
#define SUP_RISE  0.34
double cp_label_w(cairo_t *cr, double size, const char *s) {
    cairo_set_font_size(cr, size);
    const char *car = strchr(s, '^');
    cairo_text_extents_t e;
    if (!car) { cairo_text_extents(cr, s, &e); return e.x_advance; }
    char base[32]; int bl = (int)(car - s); if (bl > 31) bl = 31;
    memcpy(base, s, bl); base[bl] = 0;
    cairo_text_extents(cr, base, &e);
    double w = e.x_advance;
    cairo_set_font_size(cr, size * SUP_SCALE);
    cairo_text_extents(cr, car + 1, &e);
    cairo_set_font_size(cr, size);
    return w + e.x_advance;
}
static int svg_show(cairo_t *cr, double x, double y, double size, const char *s);
static void draw_label(cairo_t *cr, double bx, double by, double size, const char *s) {
    const char *car = strchr(s, '^');
    cairo_set_font_size(cr, size);
    if (!car) {
        if (svg_show(cr, bx, by, size, s)) return;
        cairo_move_to(cr, bx, by); cairo_show_text(cr, s); return;
    }
    char base[32]; int bl = (int)(car - s); if (bl > 31) bl = 31;
    memcpy(base, s, bl); base[bl] = 0;
    cairo_text_extents_t e; cairo_text_extents(cr, base, &e);
    if (!svg_show(cr, bx, by, size, base)) {
        cairo_move_to(cr, bx, by); cairo_show_text(cr, base);
    }
    cairo_set_font_size(cr, size * SUP_SCALE);
    if (!svg_show(cr, bx + e.x_advance, by - size * SUP_RISE,
                  size * SUP_SCALE, car + 1)) {
        cairo_move_to(cr, bx + e.x_advance, by - size * SUP_RISE);
        cairo_show_text(cr, car + 1);
    }
    cairo_set_font_size(cr, size);
}

Grob *gt_add(GTable *t, GType type, int r0, int c0, int r1, int c1) {
    if (t->ngrobs == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 64;
        t->grobs = cp_xrealloc(t->grobs, t->cap * sizeof(Grob));
    }
    Grob *g = &t->grobs[t->ngrobs++];
    memset(g, 0, sizeof *g);
    g->type = type; g->r0 = r0; g->c0 = c0; g->r1 = r1; g->c1 = c1;
    return g;
}

double gt_fixed_w(const GTable *t) {
    double w = 0;
    for (int i = 0; i < t->ncol; i++) w += t->colw[i].v;
    return w;
}
double gt_fixed_h(const GTable *t) {
    double h = 0;
    for (int i = 0; i < t->nrow; i++) h += t->rowh[i].v;
    return h;
}

/* THE resolver: sum fixed units, split the remainder among nulls by weight */
void gt_resolve(GTable *t, double x, double y, double w, double h) {
    double fix = 0, nul = 0;
    for (int i = 0; i < t->ncol; i++)
        if (t->colw[i].k == U_PT) fix += t->colw[i].v; else nul += t->colw[i].v;
    /* A tiny output must not turn flexible cells inside out. */
    double per_w = nul > 0 ? fmax(0, w - fix) / nul : 0;
    t->colx[0] = x;
    for (int i = 0; i < t->ncol; i++)
        t->colx[i + 1] = t->colx[i] +
            (t->colw[i].k == U_PT ? t->colw[i].v : t->colw[i].v * per_w);
    fix = nul = 0;
    for (int i = 0; i < t->nrow; i++)
        if (t->rowh[i].k == U_PT) fix += t->rowh[i].v; else nul += t->rowh[i].v;
    double per_h = nul > 0 ? fmax(0, h - fix) / nul : 0;
    t->rowy[0] = y;
    for (int i = 0; i < t->nrow; i++)
        t->rowy[i + 1] = t->rowy[i] +
            (t->rowh[i].k == U_PT ? t->rowh[i].v : t->rowh[i].v * per_h);
}

/* chromosome-ideogram outline: a horizontal "stadium" (semicircle end caps) with
 * an optional inward pinch over [cl, crr] (the centromere). Builds the path. */
static void ideo_path(cairo_t *cr, double xl, double xr, double top, double bot,
                      double cyc, double rad, int pinch, double cl, double crr) {
    double cc = (cl + crr) / 2, dip = (bot - top) * 0.20;
    cairo_move_to(cr, xl + rad, top);
    if (pinch) { cairo_line_to(cr, cl, top); cairo_line_to(cr, cc, top + dip);
                 cairo_line_to(cr, crr, top); }
    cairo_line_to(cr, xr - rad, top);
    cairo_arc(cr, xr - rad, cyc, rad, -M_PI / 2, M_PI / 2);      /* right cap */
    if (pinch) { cairo_line_to(cr, crr, bot); cairo_line_to(cr, cc, bot - dip);
                 cairo_line_to(cr, cl, bot); }
    cairo_line_to(cr, xl + rad, bot);
    cairo_arc(cr, xl + rad, cyc, rad, M_PI / 2, 3 * M_PI / 2);   /* left cap */
    cairo_close_path(cr);
}

/* The discrete shape palette. Six, like ggplot2's -- past that the glyphs stop
 * being tellable apart, and ggplot2 refuses rather than inventing more. Drawn
 * to roughly equal visual area so no level looks heavier than another. */
/* one point glyph, path only -- caller fills. shape 0..5. File-local: the
 * only caller is the gtable renderer below. */
static void cp_point_path(cairo_t *cr, int shape, double cx, double cy, double r) {
    switch (shape % 6) {
    case 1: {                                   /* triangle up */
        double a = r * 1.30;
        cairo_move_to(cr, cx, cy - a);
        cairo_line_to(cr, cx + a * 0.866, cy + a * 0.5);
        cairo_line_to(cr, cx - a * 0.866, cy + a * 0.5);
        cairo_close_path(cr);
        break;
    }
    case 2: {                                   /* square */
        double a = r * 0.886;
        cairo_rectangle(cr, cx - a, cy - a, 2 * a, 2 * a);
        break;
    }
    case 3: {                                   /* diamond */
        double a = r * 1.25;
        cairo_move_to(cr, cx, cy - a);
        cairo_line_to(cr, cx + a, cy);
        cairo_line_to(cr, cx, cy + a);
        cairo_line_to(cr, cx - a, cy);
        cairo_close_path(cr);
        break;
    }
    case 4: {                                   /* triangle down */
        double a = r * 1.30;
        cairo_move_to(cr, cx, cy + a);
        cairo_line_to(cr, cx + a * 0.866, cy - a * 0.5);
        cairo_line_to(cr, cx - a * 0.866, cy - a * 0.5);
        cairo_close_path(cr);
        break;
    }
    case 5: {                                   /* plus */
        double a = r * 1.25, w = r * 0.42;
        cairo_move_to(cr, cx - w, cy - a); cairo_line_to(cr, cx + w, cy - a);
        cairo_line_to(cr, cx + w, cy - w); cairo_line_to(cr, cx + a, cy - w);
        cairo_line_to(cr, cx + a, cy + w); cairo_line_to(cr, cx + w, cy + w);
        cairo_line_to(cr, cx + w, cy + a); cairo_line_to(cr, cx - w, cy + a);
        cairo_line_to(cr, cx - w, cy + w); cairo_line_to(cr, cx - a, cy + w);
        cairo_line_to(cr, cx - a, cy - w); cairo_line_to(cr, cx - w, cy - w);
        cairo_close_path(cr);
        break;
    }
    default: cairo_arc(cr, cx, cy, r, 0, 2 * M_PI); break;   /* circle */
    }
}

/* grid's arrow(): a head of `arrow_len` pt whose sides open `arrow_angle`
 * degrees off the shaft, at (x1,y1) pointing away from (x0,y0). An open head
 * is two strokes; a closed one is filled and stroked in the line colour. */
static void arrow_head(cairo_t *cr, const Grob *g, double x0, double y0,
                       double x1, double y1) {
    double dx = x1 - x0, dy = y1 - y0, d = hypot(dx, dy);
    if (!(d > 0)) return;
    dx /= d; dy /= d;
    double a = g->arrow_angle * M_PI / 180, L = g->arrow_len;
    double ca = cos(a), sa = sin(a);
    double ax = x1 - L * (dx * ca - dy * sa), ay = y1 - L * (dy * ca + dx * sa);
    double bx = x1 - L * (dx * ca + dy * sa), by = y1 - L * (dy * ca - dx * sa);
    cairo_save(cr);
    cairo_set_dash(cr, NULL, 0, 0);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
    cairo_move_to(cr, ax, ay);
    cairo_line_to(cr, x1, y1);
    cairo_line_to(cr, bx, by);
    if (g->arrow_closed) { cairo_close_path(cr); cairo_fill_preserve(cr); }
    cairo_stroke(cr);
    cairo_restore(cr);
}

/* A run of consecutive raster-flagged rect/line/polyline grobs sharing one
 * cell (the bars of a dense signal() track, matrix()'s leader fan) is drawn
 * into ONE offscreen image at 300 dpi and embedded, as geom_point(raster=)
 * does for points: tens of thousands of vector marks become a fixed-size
 * picture, while the frames, axes and text around them stay vector. */
static int raster_run_grob(const Grob *g) {
    return g->raster && (g->type == G_RECT || g->type == G_LINE || g->type == G_POLYLINE);
}
static void render_range(GTable *t, cairo_t *cr, int from, int to, int in_run);
void gt_render(GTable *t, cairo_t *cr) { render_range(t, cr, 0, t->ngrobs, 0); }
static void render_range(GTable *t, cairo_t *cr, int from, int to, int in_run) {
    for (int gi = from; gi < to; gi++) {
        Grob *g = &t->grobs[gi];
        double rx = t->colx[g->c0], rw = t->colx[g->c1 + 1] - rx;
        double ry = t->rowy[g->r0], rh = t->rowy[g->r1 + 1] - ry;
        if (!in_run && raster_run_grob(g)) {
            int j = gi + 1;
            while (j < to && raster_run_grob(&t->grobs[j])
                   && t->grobs[j].r0 == g->r0 && t->grobs[j].r1 == g->r1
                   && t->grobs[j].c0 == g->c0 && t->grobs[j].c1 == g->c1) j++;
            /* the image covers only the run's marks (npc bbox, padded by
             * the widest stroke), so a track of 40 strips is 40 strip-high
             * images, not 40 cell-high mostly-transparent ones */
            double bx0 = 1e300, by0 = 1e300, bx1 = -1e300, by1 = -1e300, lwm = 0;
            for (int k = gi; k < j; k++) {
                const Grob *q = &t->grobs[k];
                if (q->type == G_POLYLINE) {
                    for (int m = 0; m < q->n; m++) {
                        bx0 = fmin(bx0, q->px[m]); bx1 = fmax(bx1, q->px[m]);
                        by0 = fmin(by0, q->py[m]); by1 = fmax(by1, q->py[m]);
                    }
                } else if (q->type == G_RECT && !q->sub) {
                    bx0 = by0 = 0; bx1 = by1 = 1;
                } else {
                    bx0 = fmin(bx0, fmin(q->x0, q->x1)); bx1 = fmax(bx1, fmax(q->x0, q->x1));
                    by0 = fmin(by0, fmin(q->y0, q->y1)); by1 = fmax(by1, fmax(q->y0, q->y1));
                }
                if (q->type != G_RECT || q->stroke) lwm = fmax(lwm, q->lw);
            }
            bx0 = fmax(bx0, 0); by0 = fmax(by0, 0); bx1 = fmin(bx1, 1); by1 = fmin(by1, 1);
            double ox = rx + bx0 * rw - lwm, oy = ry + (1 - by1) * rh - lwm;
            double ow = (bx1 - bx0) * rw + 2 * lwm, oh = (by1 - by0) * rh + 2 * lwm;
            const double sc = 300.0 / 72.0;
            int iw = (int)ceil(ow * sc), ih = (int)ceil(oh * sc);
            if (bx1 > bx0 && by1 >= by0 && iw > 0 && ih > 0) {
                cairo_surface_t *im = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, iw, ih);
                cairo_t *ic = cairo_create(im);
                cairo_scale(ic, sc, sc);
                cairo_translate(ic, -ox, -oy);
                /* bars at 300 dpi need no antialiasing, and crisp edges
                 * keep the PNG to a few colours, a fraction of the bytes */
                int crisp = 1;     /* only rects and level lines: curves keep AA */
                for (int k = gi; k < j && crisp; k++)
                    if (t->grobs[k].type == G_POLYLINE
                        || (t->grobs[k].type == G_LINE && t->grobs[k].y0 != t->grobs[k].y1
                            && t->grobs[k].x0 != t->grobs[k].x1)) crisp = 0;
                if (crisp) cairo_set_antialias(ic, CAIRO_ANTIALIAS_NONE);
                render_range(t, ic, gi, j, 1);
                cairo_destroy(ic);
                cairo_surface_flush(im);
                cairo_save(cr);
                if (g->clip) {                 /* the marks' own cell clip */
                    cairo_rectangle(cr, rx, ry, rw, rh);
                    cairo_clip(cr);
                }
                cairo_translate(cr, ox, oy);
                cairo_scale(cr, 1.0 / sc, 1.0 / sc);
                cairo_set_source_surface(cr, im, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
                svg_note_image(cr, 0);
                cairo_paint(cr);
                cairo_restore(cr);
                cairo_surface_destroy(im);
            }
            gi = j - 1;
            continue;
        }
        /* npc -> device (npc y=0 is the cell bottom) */
#define DX(v) (rx + (v) * rw)
#define DY(v) (ry + rh - (v) * rh)
        cairo_save(cr);
        if (g->clip) {
            if (g->band_clip) {            /* a strip of the cell, not all of it */
                double by0 = DY(g->band_y1), by1 = DY(g->band_y0);
                cairo_rectangle(cr, rx, by0, rw, by1 - by0);
            } else cairo_rectangle(cr, rx, ry, rw, rh);
            cairo_clip(cr);
        }
        switch (g->type) {
        case G_RECT:
            set_col_a(cr, g->col, g->alpha);
            if (g->sub)
                cairo_rectangle(cr, DX(g->x0), DY(g->y1),
                                (g->x1 - g->x0) * rw, (g->y1 - g->y0) * rh);
            else
                cairo_rectangle(cr, rx, ry, rw, rh);
            if (g->stroke) { cairo_set_line_width(cr, g->lw); cairo_stroke(cr); }
            else cairo_fill(cr);
            break;
        case G_IMAGE: {
            /* one image pixel per cell, scaled into the sub-rect with a
             * nearest filter so cell edges stay crisp (geom_raster) */
            int iw = g->img_w, ih = g->img_h;
            int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, iw);
            cairo_surface_t *img = cairo_image_surface_create_for_data(
                g->img, CAIRO_FORMAT_ARGB32, iw, ih, stride);
            double tx0 = DX(g->x0), ty0 = DY(g->y1);          /* top-left */
            double tw = (g->x1 - g->x0) * rw, th = (g->y1 - g->y0) * rh;
            cairo_save(cr);
            cairo_translate(cr, tx0, ty0);
            cairo_scale(cr, tw / iw, th / ih);
            cairo_set_source_surface(cr, img, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr),
                                     g->img_smooth ? CAIRO_FILTER_GOOD : CAIRO_FILTER_NEAREST);
            svg_note_image(cr, !g->img_smooth);
            cairo_paint(cr);
            cairo_restore(cr);
            cairo_surface_destroy(img);
            break;
        }
        case G_IDEOGRAM: {
            /* chromosome ideogram: rounded caps, centromere pinch, banded fill.
             * px[i]/py[i] = band start/end npc-x, pcol[i] = colour; x0..x1 = the
             * centromere npc-x range (x1<=x0 => no pinch). */
            double bh = rh * 0.5, cyc = ry + rh * 0.5;
            double top = cyc - bh / 2, bot = cyc + bh / 2, rad = bh * 0.5;
            double xl = rx, xr = rx + rw;
            int pinch = g->x1 > g->x0;
            double cl = DX(g->x0), crr = DX(g->x1);
            cairo_save(cr);
            ideo_path(cr, xl, xr, top, bot, cyc, rad, pinch, cl, crr);
            cairo_clip(cr);
            for (int i = 0; i < g->n; i++) {              /* bands, clipped to shape */
                set_col(cr, g->pcol[i]);
                double bx0 = DX(g->px[i]), bx1 = DX(g->py[i]);
                cairo_rectangle(cr, bx0, top, bx1 - bx0, bh);
                cairo_fill(cr);
            }
            cairo_restore(cr);
            ideo_path(cr, xl, xr, top, bot, cyc, rad, pinch, cl, crr);   /* outline */
            { Col oc = {0.4, 0.4, 0.4, 0}; set_col(cr, oc); }
            cairo_set_line_width(cr, lw_pt(0.5));
            cairo_stroke(cr);
            break;
        }
        case G_POLYGON: {
            /* a closed, FILLED path — chord ribbons and sector bands; the
             * path is filled with the (possibly translucent) colour, and
             * stroked on top when stroke lw is set */
            set_col_a(cr, g->poly_fill_set ? g->poly_fill : g->col, g->alpha);
            for (int i = 0; i < g->n; i++) {
                if (i == 0) cairo_move_to(cr, DX(g->px[i]), DY(g->py[i]));
                else cairo_line_to(cr, DX(g->px[i]), DY(g->py[i]));
            }
            cairo_close_path(cr);
            if (g->stroke && g->lw > 0) {
                if (!g->poly_nofill) cairo_fill_preserve(cr);
                set_col(cr, g->col);
                cairo_set_line_width(cr, g->lw);
                cairo_stroke(cr);
            } else cairo_fill(cr);
            break;
        }
        case G_POLYLINE:
            set_col_a(cr, g->col, g->alpha);
            cairo_set_line_width(cr, g->lw);
            set_dash(cr, g->dash, g->lw);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            for (int i = 0; i < g->n; i++) {
                if (i == 0) cairo_move_to(cr, DX(g->px[i]), DY(g->py[i]));
                else cairo_line_to(cr, DX(g->px[i]), DY(g->py[i]));
            }
            cairo_stroke(cr);
            if (g->arrow && g->n >= 2) {
                int m = g->n - 1;
                if (g->arrow & 1) arrow_head(cr, g, DX(g->px[m - 1]), DY(g->py[m - 1]),
                                             DX(g->px[m]), DY(g->py[m]));
                if (g->arrow & 2) arrow_head(cr, g, DX(g->px[1]), DY(g->py[1]),
                                             DX(g->px[0]), DY(g->py[0]));
            }
            break;
        case G_LINE: {
            set_col_a(cr, g->col, g->alpha);
            cairo_set_line_width(cr, g->lw);
            set_dash(cr, g->dash, g->lw);
            double lx0 = DX(g->x0), ly0 = DY(g->y0);
            double lx1 = DX(g->x1), ly1 = DY(g->y1);
            /* Cairo's half-pixel rule: on a raster surface an axis-aligned
             * hairline whose centre falls between pixel rows is smeared over
             * two rows at half darkness, so a run of parallel lines (a heatmap
             * cell grid) comes out unevenly dark. Snap the constant coordinate
             * to the nearest pixel centre, in device space. Vector surfaces
             * render exact coordinates and are left alone. */
            if (g->snap && cairo_surface_get_type(cairo_get_target(cr))
                           == CAIRO_SURFACE_TYPE_IMAGE) {
                if (lx0 == lx1) {
                    double dx = lx0, dy = ly0;
                    cairo_user_to_device(cr, &dx, &dy);
                    dx = floor(dx) + 0.5;
                    cairo_device_to_user(cr, &dx, &dy);
                    lx0 = lx1 = dx;
                } else if (ly0 == ly1) {
                    double dx = lx0, dy = ly0;
                    cairo_user_to_device(cr, &dx, &dy);
                    dy = floor(dy) + 0.5;
                    cairo_device_to_user(cr, &dx, &dy);
                    ly0 = ly1 = dy;
                }
            }
            cairo_move_to(cr, lx0, ly0);
            cairo_line_to(cr, lx1, ly1);
            cairo_stroke(cr);
            if (g->arrow & 1) arrow_head(cr, g, lx0, ly0, lx1, ly1);
            if (g->arrow & 2) arrow_head(cr, g, lx1, ly1, lx0, ly0);
            cairo_set_dash(cr, NULL, 0, 0);
            break;
        }
        case G_POINTS: {
            /* Coalesce consecutive points that share a colour and radius into
             * one path and one fill. Cairo exposes no marker reuse, so a fill
             * per point emits a fresh bezier circle plus a graphics-state
             * change into the PDF/SVG stream; at 10^6 points that dominates
             * both the run time and the output size.
             *
             * Only *consecutive* runs are merged, never a sort by colour:
             * points are drawn in data order, and reordering them would put
             * every mark of one colour above every mark of another wherever
             * they overlap, which ggplot2 does not do. Within a run the result
             * is pixel-identical -- the colour is opaque (no alpha, so overlap
             * is invisible either way) and the arcs wind in one direction, so
             * nonzero-winding fills their union.
             *
             * Runs are flushed every BATCH points so a single-colour million-
             * point layer does not build one path with 10^6 sub-paths.
             *
             * Merging is *not* free of visible effect: two overlapping marks
             * drawn as separate fills leave a faint antialiased seam where one
             * covers the other, and unioning them removes it (35 of 221k pixels
             * on a 32-point mtcars scatter). grid draws each point separately,
             * so that seam is what ggplot2 shows too. It is therefore gated on
             * layer size: below BATCH_MIN nothing changes and the published
             * gallery stays byte-identical, while above it -- where the memory
             * saving is 9x and individual marks are indistinguishable anyway --
             * the batched path is used. */
            enum { BATCH = 8192, BATCH_MIN = 50000 };
            if (g->pfill || g->stroke_lw > 0) {
                /* filled glyph (geom_point(shape=21..25)): body, then outline.
                 * Vector only, per point -- figure-scale layers. */
                for (int k = 0; k < g->n; k++) {
                    double r0 = g->pradius ? g->pradius[k] : g->radius;
                    int sh = g->pshape ? g->pshape[k] : g->shape;
                    cairo_new_path(cr);          /* no join from a text's current point */
                    cp_point_path(cr, sh, DX(g->px[k]), DY(g->py[k]), r0);
                    if (g->pfill) {
                        set_col_a(cr, g->pfill[k], g->alpha);
                        if (g->stroke_lw > 0) cairo_fill_preserve(cr); else cairo_fill(cr);
                    }
                    if (g->stroke_lw > 0) {
                        set_col_a(cr, g->pcol[k], g->alpha);
                        cairo_set_line_width(cr, g->stroke_lw);
                        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                        cairo_stroke(cr);
                    }
                }
                break;
            }
            if (g->raster) {
                /* geom_point(raster=TRUE): draw the marks into an offscreen
                 * image at RASTER_DPI and embed that one image, the way ggrastr
                 * does. A dense scatter is the pathological case for a vector
                 * backend -- cairo emits a full 4-bezier circle per point, so a
                 * 10^6-point layer costs ~136 bytes each and buffers a million
                 * drawing ops -- while as an image it costs a fixed few MB no
                 * matter how many points. Axes, ticks, labels and legend are
                 * separate grobs and stay vector, so the figure is still
                 * resolution-independent everywhere it matters. */
                const double RASTER_DPI = 300.0;
                double sc = RASTER_DPI / 72.0;          /* device units are pt */
                int iw = (int)ceil(rw * sc), ih = (int)ceil(rh * sc);
                if (iw > 0 && ih > 0) {
                    cairo_surface_t *im =
                        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, iw, ih);
                    cairo_t *ic = cairo_create(im);
                    cairo_scale(ic, sc, sc);            /* draw in points */
                    for (int k = 0; k < g->n; k++) {
                        double rr = g->pradius ? g->pradius[k] : g->radius;
                        set_col_a(ic, g->pcol[k], g->alpha);
                        cp_point_path(ic, g->pshape ? g->pshape[k] : g->shape,
                                      g->px[k] * rw, rh - g->py[k] * rh, rr);
                        cairo_fill(ic);
                    }
                    cairo_destroy(ic);
                    cairo_surface_flush(im);
                    cairo_save(cr);
                    cairo_translate(cr, rx, ry);
                    cairo_scale(cr, 1.0 / sc, 1.0 / sc);
                    cairo_set_source_surface(cr, im, 0, 0);
                    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
                    svg_note_image(cr, 0);
                    cairo_paint(cr);
                    cairo_restore(cr);
                    cairo_surface_destroy(im);
                }
                break;
            }
            if (g->n < BATCH_MIN) {              /* publication-scale: unchanged */
                for (int k = 0; k < g->n; k++) {
                    set_col_a(cr, g->pcol[k], g->alpha);
                    double r0 = g->pradius ? g->pradius[k] : g->radius;
                    cp_point_path(cr, g->pshape ? g->pshape[k] : g->shape,
                                  DX(g->px[k]), DY(g->py[k]), r0);
                    cairo_fill(cr);
                }
                break;
            }
            int i = 0;
            while (i < g->n) {
                Col c = g->pcol[i];
                double rad = g->pradius ? g->pradius[i] : g->radius;  /* size aes = per-point */
                int sh = g->pshape ? g->pshape[i] : g->shape;   /* shape joins the run key */
                int j = i, nb = 0;
                set_col_a(cr, c, g->alpha);
                while (j < g->n && nb < BATCH
                       && g->pcol[j].r == c.r && g->pcol[j].g == c.g
                       && g->pcol[j].b == c.b && g->pcol[j].t == c.t
                       && (g->pradius ? g->pradius[j] : g->radius) == rad
                       && (g->pshape ? g->pshape[j] : g->shape) == sh) {
                    cairo_new_sub_path(cr);      /* else arcs join with a line */
                    cp_point_path(cr, sh, DX(g->px[j]), DY(g->py[j]), rad);
                    j++; nb++;
                }
                cairo_fill(cr);
                i = j;
            }
            break;
        }
        case G_TEXT: {
            if (!g->str || !*g->str) break;        /* nothing to set (a moved title) */
            cairo_text_extents_t e; cairo_font_extents_t fe;
            if (g->bold)
                cairo_select_font_face(cr, cp_font_family, CAIRO_FONT_SLANT_NORMAL,
                                       CAIRO_FONT_WEIGHT_BOLD);
            g_txt_bold = g->bold;
            g_txt_hj = g->svg_anchor && !g->rot90 && !g->text_box
                     && (g->hj == 0.5 || g->hj == 1) ? g->hj : 0;
            cairo_set_font_size(cr, g->size);
            cairo_text_extents(cr, g->str, &e);
            cairo_font_extents(cr, &fe);
            set_col(cr, g->col);
            double sx, sy;                 /* baseline start, current frame */
            if (g->rot == 0 && !g->rot90 && !g->text_box && strchr(g->str, '\n')) {
                /* a "\n" string stacks its lines, each placed by hjust and
                 * stepped by ggplot2's lineheight 0.9 x size; the block, not
                 * the first line, takes the vertical anchor */
                int nl = 1;
                for (const char *q = g->str; (q = strchr(q, '\n')); q++) nl++;
                double step = 0.9 * g->size;
                double blk = fe.ascent + fe.descent + (nl - 1) * step, by;
                switch (g->va) {
                case V_TOP:    by = DY(g->ty) + fe.ascent; break;
                case V_BOTTOM: by = DY(g->ty) - fe.descent - (nl - 1) * step; break;
                default:       by = DY(g->ty) - blk / 2 + fe.ascent; break;
                }
                for (const char *a = g->str; ; by += step) {
                    const char *b = strchr(a, '\n');
                    char *ln = strndup(a, b ? (size_t)(b - a) : strlen(a));
                    cairo_text_extents_t le;
                    cairo_text_extents(cr, ln, &le);
                    double bx = DX(g->tx) - g->hj * le.x_advance;
                    cairo_move_to(cr, bx, by);
                    if (!svg_show(cr, bx, by, g->size, ln)) cairo_show_text(cr, ln);
                    free(ln);
                    if (!b) break;
                    a = b + 1;
                }
                if (g->bold)
                    cairo_select_font_face(cr, cp_font_family, CAIRO_FONT_SLANT_NORMAL,
                                           CAIRO_FONT_WEIGHT_NORMAL);
                g_txt_bold = 0; g_txt_hj = 0;
                break;
            }
            if (g->rot != 0) {
                /* Arbitrary rotation about the anchor: a circular tree's tip
                 * labels radiate, so each sits at its own angle. */
                cairo_translate(cr, DX(g->tx), DY(g->ty));
                cairo_rotate(cr, -g->rot * M_PI / 180.0);
                sx = -g->hj * e.x_advance;
                sy = -e.height / 2 - e.y_bearing;
                cairo_move_to(cr, sx, sy);
            } else if (g->rot90) {
                cairo_translate(cr, DX(g->tx) + (fe.ascent - fe.descent) / 2,
                                    DY(g->ty) + e.x_advance / 2);
                cairo_rotate(cr, -M_PI / 2);
                sx = 0; sy = 0;
                cairo_move_to(cr, 0, 0);
            } else {
                double bx = DX(g->tx) - g->hj * e.x_advance, by;
                switch (g->va) {
                case V_TOP:    by = DY(g->ty) + fe.ascent; break;
                case V_BOTTOM: by = DY(g->ty) - fe.descent; break;
                default:       by = DY(g->ty) - e.height / 2 - e.y_bearing; break;
                }
                if (g->text_box) {                 /* geom_label background box */
                    double pad = g->size * 0.25;
                    double lx = bx + e.x_bearing - pad, ly = by + e.y_bearing - pad;
                    double lw = e.width + 2 * pad, lh = e.height + 2 * pad;
                    cairo_rectangle(cr, lx, ly, lw, lh);
                    set_col(cr, g->box_fill); cairo_fill_preserve(cr);
                    set_col(cr, g->box_line); cairo_set_line_width(cr, lw_pt(0.25));
                    cairo_stroke(cr);
                    set_col(cr, g->col);
                }
                cairo_move_to(cr, bx, by);
                sx = bx; sy = by;
            }
            if (!svg_show(cr, sx, sy, g->size, g->str))
                cairo_show_text(cr, g->str);
            if (g->bold)
                cairo_select_font_face(cr, cp_font_family, CAIRO_FONT_SLANT_NORMAL,
                                       CAIRO_FONT_WEIGHT_NORMAL);
            g_txt_bold = 0; g_txt_hj = 0;
            break;
        }
        case G_AXIS_X: {
            /* ticks + labels anchored to the TOP of the cell, pt units;
             * reusable both for the bottom axis row and for staircase
             * axes drawn into an absent panel's cell */
            cairo_font_extents_t fe;
            /* an axis carries its own size when the mode wants one (track
             * mode's flat SZ_TRACK); otherwise the grammar's axis text size */
            double asz = g->size > 0 ? g->size : SZ_TICK;
            cairo_set_font_size(cr, asz);
            cairo_font_extents(cr, &fe);
            if (!g->hide_ticks) {
                set_col(cr, g->axis_styled ? g->tick_col : C_TICK);
                cairo_set_line_width(cr, lw_pt(0.5) * cp_line_scale);
                for (int i = 0; i < g->n; i++) {
                    cairo_move_to(cr, DX(g->px[i]), ry);
                    cairo_line_to(cr, DX(g->px[i]), ry + TICK_LEN);
                }
                for (int i = 0; i < g->mtn; i++) {          /* log minor ticks */
                    cairo_move_to(cr, DX(g->mtpos[i]), ry);
                    cairo_line_to(cr, DX(g->mtpos[i]), ry + g->mtlen[i]);
                }
                cairo_stroke(cr);
            }
            if (!g->hide_text) {
                set_col(cr, g->axis_styled ? g->text_col : C_AXTXT);
                for (int i = 0; i < g->n; i++) {
                    double w = cp_label_w(cr, asz, g->labels[i]);
                    double pos = g->label_pos ? g->label_pos[i] : g->px[i];
                    if (g->label_angle != 0) {
                        /* Rotated labels end AT their tick and run up to the
                         * right, as ggplot2's angle= with hjust=1 does, so a
                         * long name leans away from its neighbour instead of
                         * overrunning it. */
                        cairo_save(cr);
                        cairo_translate(cr, DX(pos), ry + TICK_LEN + TXT_GAP);
                        cairo_rotate(cr, -g->label_angle * M_PI / 180.0);
                        draw_label(cr, -w, fe.ascent * 0.36, asz, g->labels[i]);
                        cairo_restore(cr);
                    } else {
                        draw_label(cr, DX(pos) - w / 2,
                                   ry + TICK_LEN + TXT_GAP + fe.ascent, asz, g->labels[i]);
                    }
                }
            }
            break;
        }
        case G_AXIS_Y: {
            /* ticks + right-aligned labels anchored to the RIGHT edge */
            cairo_set_font_size(cr, SZ_TICK);
            double right = rx + rw - g->axis_pad;   /* a y annotation band sits in the pad */
            if (!g->hide_ticks) {
                set_col(cr, g->axis_styled ? g->tick_col : C_TICK);
                cairo_set_line_width(cr, lw_pt(0.5) * cp_line_scale);
                for (int i = 0; i < g->n; i++) {
                    cairo_move_to(cr, right - TICK_LEN, DY(g->py[i]));
                    cairo_line_to(cr, right, DY(g->py[i]));
                }
                for (int i = 0; i < g->mtn; i++) {          /* log minor ticks */
                    cairo_move_to(cr, right - g->mtlen[i], DY(g->mtpos[i]));
                    cairo_line_to(cr, right, DY(g->mtpos[i]));
                }
                cairo_stroke(cr);
            }
            if (g->hide_text) break;
            set_col(cr, g->axis_styled ? g->text_col : C_AXTXT);
            for (int i = 0; i < g->n; i++) {
                const char *s = g->labels[i], *car = strchr(s, '^');
                char base[32];
                if (car) { int bl = (int)(car - s); if (bl > 31) bl = 31; memcpy(base, s, bl); base[bl] = 0; }
                cairo_text_extents_t e;
                cairo_text_extents(cr, car ? base : s, &e);   /* vertical metrics from the "10" part */
                double w = cp_label_w(cr, SZ_TICK, s);
                draw_label(cr, right - TICK_LEN - TXT_GAP - w,
                           DY(g->py[i]) - e.height / 2 - e.y_bearing, SZ_TICK, s);
            }
            break;
        }
        case G_TABLE: {
            /* sub=1 top-aligns the child in its cell (a row of per-panel
             * legend blocks reads ragged when each centres on its own
             * height); n=1 anchors the child's CENTRE at (tx, ty) npc of
             * the cell (theme legend.position.inside — plot npc, y up);
             * default stays centred, as the margin legends want. */
            double cw = gt_fixed_w(g->child), ch = gt_fixed_h(g->child);
            double ox, oy;
            if (g->n == 1) {
                ox = rx + g->tx * rw - cw / 2;
                oy = ry + (1 - g->ty) * rh - ch / 2;
            } else {
                ox = rx + (rw - cw) / 2;
                oy = g->sub ? ry : ry + (rh - ch) / 2;
            }
            gt_resolve(g->child, ox, oy, cw, ch);
            gt_render(g->child, cr);
            break;
        }
        }
        cairo_restore(cr);
#undef DX
#undef DY
    }
}
