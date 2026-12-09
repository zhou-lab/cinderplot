/* cinderplot.c — CLI entry point.
 *
 * Two front doors, one code path: a DSL expression (verbatim ggplot2
 * subset), or shortcut flags that DESUGAR into the same DSL string.
 * --dump-spec prints the desugared spec.
 *
 *   cinderplot 'mtcars.csv + aes(hp, mpg, colour=factor(cyl)) + geom_point()'
 *   cinderplot mtcars.csv -x hp -y mpg -c cyl -f gear -t "Title" -o fig.pdf
 *   q "select ..." | cinderplot -x date -y value
 */
#include "cinderplot.h"
#include <stdarg.h>
/* Build identity printed by --version: `git describe` from the Makefile
 * (tag-distance-hash, "-dirty" when uncommitted). A version string alone
 * never identified a build -- two binaries both saying 0.7.0 once differed
 * by a feature -- so this is what to ask a reporter for. */
#ifndef CINDERPLOT_BUILD
#define CINDERPLOT_BUILD "unknown"
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <strings.h>   /* strcasecmp */

/* The figure font, read by every cairo_select_font_face() site across the
 * seven modes; --font FAMILY overrides it below. */
const char *cp_font_family = FONT_FAMILY_DEFAULT;
double cp_line_scale = 1.0;
/* base font size in pt for every label, all seven modes; --font-size PT sets it
 * and theme_*(base_size=) overrides that per figure. 11.0 is the ggplot2
 * theme_gray default and reproduces the former compile-time SZ_BASE exactly. */
double cp_base_size = 11.0;
double cp_key_w = 17.3, cp_key_h = 17.3, cp_key_gap = HALF_LINE * 0.4;
double cp_legend_text_sz = 0, cp_legend_title_sz = 0;
double cp_title_sz = 0, cp_axis_text_sz = 0, cp_axis_title_sz = 0;
double cp_cbar_w = 0, cp_cbar_h = 0;

static const char *USAGE =
    "usage: cinderplot [DSL-expr | flags] [data] out.{pdf,svg,png}\n"
    "         output is REQUIRED — a trailing filename or -o FILE (format from the extension)\n"
    "         data: a leading DSL token, or omitted / '-' / 'stdin' = read stdin\n"
    "  DSL:   'data.csv + aes(x, y, colour=factor(g)) + geom_point() + facet_wrap(~g)'\n"
    "  flags: -x COL -y COL [-c COL] [-f COL] [-t TITLE] [-m point|line|col|histogram|boxplot|bar] [--log x|y|xy]\n"
    "         -r/--region chr:start-end (track mode) · -H/--no-header · --no-legend\n"
    "         --size WxH (partial Wx / xH auto-fits) · --dpi N · --font FAMILY · --font-size PT · --dump-spec · -V/-v/--version · --help\n";

/* A modern, sectioned --help. Colour is enabled for a TTY (or CLICOLOR_FORCE)
 * and suppressed by NO_COLOR, so piped/redirected output stays plain text. */
static void print_help(void) {
    int color = (isatty(fileno(stdout)) || getenv("CLICOLOR_FORCE")) && !getenv("NO_COLOR");
    const char *E  = color ? "\033[1;38;5;208m" : "";   /* ember, bold (name)     */
    const char *H  = color ? "\033[1;38;5;214m" : "";   /* amber, bold (headings) */
    const char *K  = color ? "\033[38;5;80m"    : "";   /* cyan  (code / keywords)*/
    const char *G  = color ? "\033[38;5;114m"   : "";   /* green (verbs)          */
    const char *D  = color ? "\033[38;5;245m"   : "";   /* dim grey (comments)    */
    const char *R  = color ? "\033[0m"          : "";   /* reset                  */

    printf("\n  %s◆ cinderplot%s %s%s%s   %sggplot2-quality plots from a tiny grammar — pure C, no R%s\n\n",
           E, R, D, CINDERPLOT_VERSION, R, D, R);

    printf("  %sUSAGE%s\n", H, R);
    printf("    cinderplot %s'<expr>'%s out.{pdf,svg,png} [options]      %s# output required (or -o FILE)%s\n", K, R, D, R);
    printf("    cat data.tsv | cinderplot %s'heatmap(…)'%s out.png       %s# data piped on stdin%s\n", K, R, D, R);
    printf("    cinderplot %s-x%s COL %s-y%s COL data.csv out.pdf            %s# shortcut flags → grammar%s\n\n",
           G, R, G, R, D, R);

    printf("  %sGRAMMAR%s   %s(compose layers with %s+%s%s)%s\n", H, R, D, K, R, D, R);
    printf("    %sdata.csv%s        a CSV/TSV path — or %s-%s / %sstdin%s / omitted = pipe, %s.gz%s = gzip/bgzip\n", K, R, K, R, K, R, K, R);
    printf("    %saes%s(x, y, …)    map columns to aesthetics\n", G, R);
    printf("    %sgeom_*%s()        point · jitter · line · smooth · col · bar · histogram · density · boxplot · tile · raster\n", G, R);
    printf("                    segment · rect · errorbar · linerange · text · label · *_repel · h/v/abline\n");
    printf("    %sfacet_wrap%s(~g)  small multiples — %sfacet_grid%s(r ~ c) for a two-way grid\n", G, R, G, R);
    printf("    %sscale_*%s · %stheme_*%s · %slabs%s(title=…) · %sguides%s() · %scoord_*%s()\n", G, R, G, R, G, R, G, R, G, R);

    printf("\n  %sSEVEN MODES%s   %s(chosen from the verbs you use)%s\n", H, R, D, R);
    printf("    %splots%s     %saes(…) + geom_*()%s              %s— the ggplot2 grammar%s\n", G, R, K, R, D, R);
    printf("    %sheatmaps%s  %sheatmap() + annotation()%s       %s— clustering, dendrograms%s\n", G, R, K, R, D, R);
    printf("    %sgenome%s    %sregion() + genes() + matrix()%s  %s— locus browser, tabix tracks%s\n", G, R, K, R, D, R);
    printf("    %strees%s     %sgeom_tree() + geom_tiplab()%s    %s— Newick input, not a table%s\n", G, R, K, R, D, R);
    printf("    %schords%s    %schord(...)%s                     %s— from/to/value links, circlize-style%s\n", G, R, K, R, D, R);
    printf("    %svenns%s     %svenn(...)%s                      %s— item x set membership, dots per sample%s\n", G, R, K, R, D, R);
    printf("    %supsets%s    %supset(...)%s                     %s— intersection bars over a set-membership matrix%s\n", G, R, K, R, D, R);

    printf("\n  %sEXAMPLES%s\n", H, R);
    printf("    %scinderplot%s %s'mtcars.csv + aes(wt, mpg, colour=factor(cyl)) + geom_point()'%s -o s.pdf\n", D, R, K, R);
    printf("    %scinderplot%s %s'expr.tsv + heatmap(cluster=both, rownames=right)'%s -o h.png\n", D, R, K, R);
    printf("    %scinderplot%s %s'region() + genes(\"genes.bed.gz\") + matrix(\"betas.tsv\")'%s -o r.svg\n", D, R, K, R);
    printf("    %scinderplot%s %s'taxonomy.tre + geom_tree() + geom_tiplab()'%s -o t.pdf\n", D, R, K, R);
    printf("    %scinderplot%s %s'links.csv + chord(from=\"src\", to=\"dst\", value=\"n\")'%s -o c.svg\n", D, R, K, R);

    printf("\n  %sOPTIONS%s\n", H, R);
    printf("    %s-o%s FILE %sor%s FILE  output %s(required)%s — format from the extension (%s.pdf .svg .png%s)\n", G, R, D, R, D, R, K, R);
    printf("    %s--size%s WxH     inches; a partial %sWx%s or %sxH%s auto-fits the other axis %s(omit = auto)%s\n", G, R, K, R, K, R, D, R);
    printf("    %s--dpi%s N        raster density for %s.png%s %s(default 96)%s\n", G, R, K, R, D, R);
    printf("    %s--tight%s        crop the page to what is drawn, no empty margin %s(--size stays the layout budget)%s\n", G, R, D, R);
    printf("    %s--font%s FAMILY  figure font, all modes %s(default Arial; warns if not found)%s\n", G, R, D, R);
    printf("    %s--font-size%s PT  base label size in pt %s(1..100, default 11; theme_*(base_size=) overrides)%s\n", G, R, D, R);
    printf("    %s--editable-svg%s labels as %s<text>%s elements (svglite-style, retypable in Inkscape;\n", G, R, K, R);
    printf("                   %sCINDERPLOT_EDITABLE_SVG=1 makes it your default; --outline-svg overrides)%s\n", D, R);
    printf("    %s--transparent%s  no white ground under an %s.svg%s/%s.png%s %s(default: white, as ggplot2 and R's svg() paint)%s\n", G, R, K, R, K, R, D, R);
    printf("    %s-H, --no-header%s headerless input — columns become %sV1, V2, …%s %s(R style)%s\n", G, R, K, R, D, R);
    printf("    %s--no-legend%s    drop every guide (colour/fill, size, shape, linetype) %s(guides(colour=\"none\") drops one)%s\n", G, R, D, R);
    printf("    %s-r, --region%s CHR:START-END   the window for track mode, when region() is left empty\n", G, R);
    printf("    %s-x -y -c -f -t -m --log%s   shortcut flags that desugar to the grammar (not with a DSL expression)\n", G, R);
    printf("    %s--dump-spec%s    print the desugared DSL; renders too only with -o FILE\n", G, R);
    printf("    %s-V, --version%s  ·  %s-h, --help%s\n", G, R, G, R);

    printf("\n  %sdocs%s  https://zhou-lab.github.io/cinderplot\n\n", D, R);
}

static int appendf(char *buf, size_t cap, size_t *len, const char *fmt, ...) {
    if (*len >= cap) return -1;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *len, cap - *len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *len) return -1;
    *len += (size_t)n;
    return 0;
}

static int append_quoted(char *buf, size_t cap, size_t *len, const char *s) {
    if (appendf(buf, cap, len, "\"")) return -1;
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') {
            if (appendf(buf, cap, len, "\\%c", *s)) return -1;
        } else if (*s == '\n') {
            if (appendf(buf, cap, len, "\\n")) return -1;
        } else if (appendf(buf, cap, len, "%c", *s)) return -1;
    }
    return appendf(buf, cap, len, "\"");
}

/* fontconfig, pulled in by Cairo, looks for its config under the prefix it was
 * COMPILED with. A conda Cairo built elsewhere therefore misses it and prints
 *
 *   Fontconfig error: Cannot load default config file: File not found
 *
 * on every run, before main() gets a say. The render is unaffected -- it falls
 * back to defaults and still finds the fonts -- but the message goes to stderr,
 * once per invocation, and stderr is where this tool puts things worth reading
 * ("removed N rows with missing values"). A warning that always fires teaches
 * you to ignore the stream that carries the real ones.
 *
 * So point fontconfig at the system config before Cairo initialises, unless the
 * caller has already chosen one. Nothing here overrides a deliberate setting,
 * and if there is no system config we are no worse off than before. */
static void quiet_fontconfig(void) {
    if (getenv("FONTCONFIG_FILE") || getenv("FONTCONFIG_PATH")) return;
    static const char *cands[] = { "/etc/fonts/fonts.conf",
                                   "/usr/local/etc/fonts/fonts.conf",
                                   "/opt/homebrew/etc/fonts/fonts.conf" };
    for (size_t i = 0; i < sizeof cands / sizeof *cands; i++) {
        FILE *f = fopen(cands[i], "r");
        if (!f) continue;
        fclose(f);
        setenv("FONTCONFIG_FILE", cands[i], 0);
        return;
    }
}

/* Cairo's toy font API cannot fail: a family the backend does not know is
 * silently substituted with its default, so a mistyped --font would render in
 * the fallback and say nothing. There is no portable "did it resolve" query
 * either, so probe by metrics: measure a string under the requested family
 * and under a name that cannot exist, and if every extent agrees the request
 * fell back too. Only false positive: explicitly naming the backend's own
 * default family — the figure is still right in that case. */
static int font_resolves(const char *family) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
    cairo_t *cr = cairo_create(s);
    const char *probe = "AQWjgq10 kern metrics";
    cairo_text_extents_t t1, t2;
    cairo_font_extents_t f1, f2;
    cairo_select_font_face(cr, family, CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 100);
    cairo_text_extents(cr, probe, &t1);
    cairo_font_extents(cr, &f1);
    cairo_select_font_face(cr, "cinderplot-no-such-family-8c1f",
                           CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_text_extents(cr, probe, &t2);
    cairo_font_extents(cr, &f2);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    return memcmp(&t1, &t2, sizeof t1) != 0 || memcmp(&f1, &f2, sizeof f1) != 0;
}

int main(int argc, char **argv) {
    quiet_fontconfig();
    /* personal default for the chrome line width, as an actual ggplot
     * base_line_size value (0.5 = the ggplot2 default; 0.25 = half-weight
     * axes). A spec-level theme_*(base_line_size=) overrides it. */
    {
        const char *ev = getenv("CINDERPLOT_BASE_LINE_SIZE");
        if (ev && *ev) {
            char *end;
            double v = strtod(ev, &end);
            if (*end || !(v > 0))
                fprintf(stderr, "cinderplot: warning: ignoring "
                        "CINDERPLOT_BASE_LINE_SIZE=\"%s\" (needs a number > 0)\n", ev);
            else cp_line_scale = v / 0.5;
        }
    }
    const char *out = NULL, *expr = NULL, *data = NULL;   /* output is required */
    const char *fx = NULL, *fy = NULL, *fc = NULL, *ff = NULL, *ft = NULL;
    const char *fm = "point", *flog = NULL, *fregion = NULL;
    const char *pos[8]; int npos = 0;                     /* bare positionals */
    double w_in = 0, h_in = 0, dpi = 96;   /* 0 = auto-fit that axis */
    int dump = 0, no_legend = 0, editable_svg = 0, outline_svg = 0;

    if (argc == 1) { print_help(); return 0; }   /* bare invocation -> full help */

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        /* --flag=value spellings: split once, then read as --flag value */
        char eqflag[32];
        if (!strncmp(a, "--", 2) && strchr(a, '=')) {
            const char *eq = strchr(a, '=');
            size_t fl = (size_t)(eq - a);
            if (fl < sizeof eqflag) {
                memcpy(eqflag, a, fl); eqflag[fl] = 0;
                if (!strcmp(eqflag, "--size") || !strcmp(eqflag, "--dpi") || !strcmp(eqflag, "--font")
                    || !strcmp(eqflag, "--font-size")
                    || !strcmp(eqflag, "--log") || !strcmp(eqflag, "--region")) {
                    argv[i] = (char *)eq + 1; i--;      /* ++i below re-reads it as the value */
                    a = eqflag;
                }
            }
        }
        if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "-x") && i + 1 < argc) fx = argv[++i];
        else if (!strcmp(a, "-y") && i + 1 < argc) fy = argv[++i];
        else if (!strcmp(a, "-c") && i + 1 < argc) fc = argv[++i];
        else if (!strcmp(a, "-f") && i + 1 < argc) ff = argv[++i];
        else if (!strcmp(a, "-t") && i + 1 < argc) ft = argv[++i];
        else if (!strcmp(a, "-m") && i + 1 < argc) fm = argv[++i];
        else if (!strcmp(a, "--log") && i + 1 < argc) flog = argv[++i];
        else if ((!strcmp(a, "-r") || !strcmp(a, "--region")) && i + 1 < argc) fregion = argv[++i];
        else if (!strcmp(a, "--size") && i + 1 < argc) {
            /* WxH, or a partial Wx / xH (missing side = auto-fit). */
            const char *s = argv[++i], *xp = strchr(s, 'x');
            char wbuf[64], hbuf[64], tail;
            size_t wl = xp ? (size_t)(xp - s) : 0;
            if (!xp || wl >= sizeof wbuf) {
                fprintf(stderr, "cinderplot: bad --size, expected WxH (or Wx / xH) in inches\n%s", USAGE);
                return 1;
            }
            memcpy(wbuf, s, wl); wbuf[wl] = 0;
            snprintf(hbuf, sizeof hbuf, "%s", xp + 1);
            w_in = h_in = 0;                              /* empty side stays auto */
            if ((*wbuf && (sscanf(wbuf, "%lf%c", &w_in, &tail) != 1 || !isfinite(w_in) || w_in <= 0)) ||
                (*hbuf && (sscanf(hbuf, "%lf%c", &h_in, &tail) != 1 || !isfinite(h_in) || h_in <= 0))) {
                fprintf(stderr, "cinderplot: bad --size, expected WxH (or Wx / xH) in inches\n%s", USAGE);
                return 1;
            }
        }
        else if (!strcmp(a, "--dpi") && i + 1 < argc) {
            dpi = atof(argv[++i]);
            if (!(dpi > 0) || dpi > 2400) {
                fprintf(stderr, "cinderplot: bad --dpi, expected 1..2400\n%s", USAGE);
                return 1;
            }
        }
        else if (!strcmp(a, "--font") && i + 1 < argc) cp_font_family = argv[++i];
        else if (!strcmp(a, "--font-size") && i + 1 < argc) {
            const char *s = argv[++i]; char *end;
            double v = strtod(s, &end);
            if (*end || !isfinite(v) || v < 1 || v > 100) {
                fprintf(stderr, "cinderplot: bad --font-size, expected a number 1..100 (pt)\n%s", USAGE);
                return 1;
            }
            cp_base_size = v;
        }
        else if (!strcmp(a, "--editable-svg")) editable_svg = 1;
        else if (!strcmp(a, "--outline-svg")) outline_svg = 1;
        else if (!strcmp(a, "--transparent")) cp_set_transparent(1);
        else if (!strcmp(a, "--tight")) cp_set_tight(1);
        else if (!strcmp(a, "--dump-spec")) dump = 1;
        else if (!strcmp(a, "--no-header") || !strcmp(a, "-H")) cp_set_no_header(1);
        else if (!strcmp(a, "--no-legend")) no_legend = 1;
        else if (!strcmp(a, "--version") || !strcmp(a, "-V") || !strcmp(a, "-v")) { printf("cinderplot %s (%s)\n", CINDERPLOT_VERSION, CINDERPLOT_BUILD); return 0; }
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { print_help(); return 0; }
        else if (strchr(a, '(')) expr = a;
        /* a recognized value-flag that fell through the branches above was given
         * as the final token with no value: report that, not "unknown flag". */
        else if (!strcmp(a, "-o") || !strcmp(a, "-x") || !strcmp(a, "-y") ||
                 !strcmp(a, "-c") || !strcmp(a, "-f") || !strcmp(a, "-t") ||
                 !strcmp(a, "-m") || !strcmp(a, "--log") || !strcmp(a, "-r") ||
                 !strcmp(a, "--region") || !strcmp(a, "--size") ||
                 !strcmp(a, "--dpi") || !strcmp(a, "--font") ||
                 !strcmp(a, "--font-size")) {
            fprintf(stderr, "cinderplot: missing argument for %s\n%s", a, USAGE);
            return 1;
        }
        else if (a[0] == '-' && a[1]) { fprintf(stderr, "cinderplot: unknown flag %s\n%s", a, USAGE); return 1; }
        else if (npos < 8) pos[npos++] = a;
        else {
            /* the 9th used to vanish, taking the output name with it */
            fprintf(stderr, "cinderplot: too many arguments (`%s`); expected at most "
                    "an expression, a data file and an output\n%s", a, USAGE);
            return 1;
        }
    }

    /* Resolve output + primary data from bare positionals. Output is required:
     * -o wins, else the LAST positional. A remaining leading positional is the
     * (flag-mode) data file. In DSL mode the data lives in the expression, so
     * the sole positional is the output. */
    if (!out && !dump && npos > 0) out = pos[--npos];   /* dump takes no output */
    if (npos > 0) data = pos[0];
    if (!out && !dump) {                             /* --dump-spec just inspects */
        fprintf(stderr, "cinderplot: no output file — give -o FILE or a trailing FILENAME\n%s", USAGE);
        return 1;
    }
    if (out) {
        /* The format comes from the extension and nothing else, so an
         * unknown one used to write PDF bytes under fig.jpg; `-` became a
         * file literally named "-"; and out == data overwrote the input. */
        const char *dot = strrchr(out, '.');
        const char *slash = strrchr(out, '/');
        if (slash && dot && dot < slash) dot = NULL;   /* dot in a directory name */
        /* Character devices carry no extension and are not files to name:
         * /dev/stdout and /dev/fd/N are a pipe (a PDF stream), /dev/null is
         * the "render it but keep nothing" check a shell loop uses. Both skip
         * the extension rule; everything else must say its format. */
        int is_stream = !strcmp(out, "/dev/stdout") || !strncmp(out, "/dev/fd/", 8)
                      || !strcmp(out, "/dev/null");
        if (!strcmp(out, "-")) {
            fprintf(stderr, "cinderplot: -o - would write a file named `-`; the format "
                    "comes from the extension. For a pipe use -o /dev/stdout (a PDF stream)\n");
            return 1;
        }
        if (!is_stream
            && (!dot || (strcasecmp(dot, ".pdf") && strcasecmp(dot, ".svg") && strcasecmp(dot, ".png")))) {
            fprintf(stderr, "cinderplot: output must end in .pdf, .svg or .png (got `%s`)\n", out);
            return 1;
        }
        if (data && !strcmp(data, out)) {
            fprintf(stderr, "cinderplot: output `%s` is the data file; refusing to overwrite it\n", out);
            return 1;
        }
        /* a missing directory fails inside cairo with no path in the message */
        char dir[4096];
        if (is_stream) ;
        else if (slash && (size_t)(slash - out) < sizeof dir) {
            memcpy(dir, out, slash - out); dir[slash - out] = 0;
            if (access(*dir ? dir : "/", W_OK)) {
                fprintf(stderr, "cinderplot: cannot write `%s`: directory `%s` is missing or "
                        "not writable\n", out, dir);
                return 1;
            }
        } else if (access(".", W_OK)) {
            fprintf(stderr, "cinderplot: cannot write `%s`: the current directory is not "
                    "writable\n", out);
            return 1;
        }
    }

    /* Editable SVG text is chosen three ways: --editable-svg for one run,
     * CINDERPLOT_EDITABLE_SVG=1 in the environment as a personal default
     * (set once in ~/.bashrc by the Inkscape-bound), or --outline-svg to
     * override that env var for a single render. The TOOL default stays
     * Cairo's glyph outlines: an embedded or published SVG must render
     * identically without the font installed, and a default that depends on
     * who is logged in would make two machines disagree about the same
     * command. The env var is ambient, so it is silently inert on non-svg
     * outputs; the explicit flags on a non-svg output error. */
    {
        const char *dot = out ? strrchr(out, '.') : NULL;
        int is_svg = dot && !strcasecmp(dot, ".svg");
        const char *ev = getenv("CINDERPLOT_EDITABLE_SVG");
        int env_on = ev && *ev && strcmp(ev, "0");
        if (editable_svg && outline_svg) {
            fprintf(stderr, "cinderplot: --editable-svg and --outline-svg "
                    "contradict each other\n");
            return 1;
        }
        if ((editable_svg || outline_svg) && !is_svg) {
            fprintf(stderr, "cinderplot: %s needs an .svg output\n",
                    editable_svg ? "--editable-svg" : "--outline-svg");
            return 1;
        }
        if (is_svg && !outline_svg && (editable_svg || env_on))
            cp_set_svg_text(1);
    }

    /* Warn — once, up front — when --font names a family the backend cannot
     * find, because Cairo will substitute its default without a word. */
    if (strcmp(cp_font_family, FONT_FAMILY_DEFAULT) && !font_resolves(cp_font_family))
        fprintf(stderr, "cinderplot: warning: font family \"%s\" not found; "
                "the font backend substituted its default (fc-list shows the "
                "families it knows)\n", cp_font_family);


    char buf[4096];
    int quick = fx || fy || fc || ff || ft || flog || strcmp(fm, "point");
    if (expr && quick) {
        /* the flags desugar INTO a DSL string; beside one they were dropped */
        fprintf(stderr, "cinderplot: -x/-y/-c/-f/-t/-m/--log build a spec and cannot be "
                "combined with a DSL expression; put the mapping in aes() and the "
                "title in labs()\n");
        return 1;
    }
    if (flog && strcmp(flog, "x") && strcmp(flog, "y") && strcmp(flog, "xy") && strcmp(flog, "yx")) {
        fprintf(stderr, "cinderplot: --log must be x, y or xy (got `%s`)\n", flog);
        return 1;
    }
    if (!expr) {
        int hist = !strcmp(fm, "histogram");
        int box = !strcmp(fm, "boxplot");
        int bar = !strcmp(fm, "bar");
        if (strcmp(fm, "point") && strcmp(fm, "line") && strcmp(fm, "col") && !hist && !box && !bar) {
            fprintf(stderr, "cinderplot: -m must be point, line, col, histogram, boxplot or bar "
                    "(got `%s`)\n", fm);
            return 1;
        }
        if (!fx && !quick) {
            fprintf(stderr, "cinderplot: no expression given; pass a DSL string "
                    "('data.csv + aes(x, y) + geom_point()') or the -x/-y flags\n%s", USAGE);
            return 1;
        }
        if (!fx) { fprintf(stderr, "cinderplot: the flag form needs -x COL\n%s", USAGE); return 1; }
        if (!fy && !hist && !bar) {
            fprintf(stderr, "cinderplot: -x without -y: -m %s needs both axes (only -m histogram "
                    "and -m bar compute y from x)\n%s", fm, USAGE);
            return 1;
        }
        size_t n = 0;
        /* boxplot and bar need a discrete x — wrap the column in factor() */
        int bad = (box || bar) ? appendf(buf, sizeof buf, &n, "%s + aes(x=factor(%s)", data ? data : "-", fx)
                               : appendf(buf, sizeof buf, &n, "%s + aes(x=%s", data ? data : "-", fx);
        if (!bad && fy) bad = appendf(buf, sizeof buf, &n, ", y=%s", fy);
        if (!bad && fc) bad = appendf(buf, sizeof buf, &n, ", colour=factor(%s)", fc);
        if (!bad) bad = appendf(buf, sizeof buf, &n, ") + geom_%s()", fm);
        if (!bad && ff) bad = appendf(buf, sizeof buf, &n, " + facet_wrap(~%s)", ff);
        if (!bad && flog && strchr(flog, 'x')) bad = appendf(buf, sizeof buf, &n, " + scale_x_log10()");
        if (!bad && flog && strchr(flog, 'y')) bad = appendf(buf, sizeof buf, &n, " + scale_y_log10()");
        if (!bad && ft) {
            bad = appendf(buf, sizeof buf, &n, " + labs(title=");
            if (!bad) bad = append_quoted(buf, sizeof buf, &n, ft);
            if (!bad) bad = appendf(buf, sizeof buf, &n, ")");
        }
        if (bad) {
            fprintf(stderr, "cinderplot: generated plot expression is too long\n");
            return 1;
        }
        expr = buf;
    }
    if (dump) printf("%s\n", expr);                 /* inspect the desugared DSL */
    if (!out) return 0;                             /* --dump-spec with no output: print only */
    cp_set_dpi(dpi);

    char err[CP_ERRLEN] = "";
    PlotSpec spec;
    if (dsl_parse(expr, &spec, err)) {
        fprintf(stderr, "cinderplot: %s\n", err);
        return 1;
    }
    /* primary data precedence: a leading DSL token (sets spec.data_path in the
     * parser) -> a positional data arg -> stdin. So 'heatmap(...)' alone reads a
     * pipe, and a bare data filename is honoured instead of silently ignored. */
    if (!spec.data_path) spec.data_path = (char *)(data ? data : "-");
    if (!strcmp(spec.data_path, out)) {
        fprintf(stderr, "cinderplot: output `%s` is the data file; refusing to overwrite it\n", out);
        return 1;
    }
    if (no_legend)                          /* --no-legend: every guide */
        spec.no_legend = spec.no_legend_size = spec.no_legend_shape = 1;
    if (no_legend) spec.no_legend_linetype = spec.no_legend_fill = spec.no_legend_colour = 1;
    if (no_legend) spec.no_legend_alpha = 1;
    /* base font size: a spec-level theme_*(base_size=) beats the --font-size flag
     * (which has already set cp_base_size), exactly as base_line_size beats the
     * env var. Set here, before any mode dispatch, so all seven modes see it. */
    if (spec.base_size > 0) cp_base_size = spec.base_size;
    if (spec.key_w > 0) cp_key_w = spec.key_w;   /* theme(legend.key.*=) */
    if (spec.key_h > 0) cp_key_h = spec.key_h;
    if (spec.has_key_gap) cp_key_gap = spec.key_gap;
    if (spec.legend_text_sz) cp_legend_text_sz = spec.legend_text_sz;   /* theme(legend.text=) */
    if (spec.legend_title_sz) cp_legend_title_sz = spec.legend_title_sz; /* theme(legend.title=) */
    if (spec.title_sz) cp_title_sz = spec.title_sz;                     /* theme(plot.title=) */
    if (spec.axis_text_sz) cp_axis_text_sz = spec.axis_text_sz;         /* theme(axis.text=) */
    if (spec.axis_title_sz) cp_axis_title_sz = spec.axis_title_sz;      /* theme(axis.title=) */
    cp_cbar_w = spec.cbar_w; cp_cbar_h = spec.cbar_h;                 /* guide_colourbar() */

    /* 0 = auto-fit: track & heatmap modes size themselves from content;
     * grammar mode keeps the classic 6x4in default. */
    double w_pt = w_in * 72, h_pt = h_in * 72;
    if (spec.ntracks > 0) {                      /* track (locus-browser) mode */
        if (!spec.region) spec.region = (char *)fregion;   /* --region flag */
        if (render_tracks(&spec, out, w_pt, h_pt, err)) {
            fprintf(stderr, "cinderplot: %s\n", err);
            return 1;
        }
        fprintf(stderr, "wrote %s\n", out);
        return 0;
    }
    if (spec.tree_mode) {                        /* Newick tree mode */
        if (render_tree(&spec, out, w_pt, h_pt, err)) {
            fprintf(stderr, "cinderplot: %s\n", err);
            return 1;
        }
        fprintf(stderr, "wrote %s\n", out);
        return 0;
    }
    /* annotation() beside aes()/geom_* is a grammar-mode band (dsl_parse has
     * already vetted the combination), so only a pure heatmap spec comes here */
    if (spec.upset_mode) {                       /* UpSet plot mode */
        if (render_upset(&spec, spec.data_path ? spec.data_path : data,
                         out, w_pt, h_pt, err)) {
            fprintf(stderr, "cinderplot: %s\n", err);
            return 1;
        }
        fprintf(stderr, "wrote %s\n", out);
        return 0;
    }
    if (spec.venn_mode) {                        /* Venn diagram mode */
        if (render_venn(&spec, spec.data_path ? spec.data_path : data,
                        out, w_pt, h_pt, err)) {
            fprintf(stderr, "cinderplot: %s\n", err);
            return 1;
        }
        fprintf(stderr, "wrote %s\n", out);
        return 0;
    }
    if (spec.chord_mode) {                       /* chord diagram mode */
        if (render_chord(&spec, spec.data_path ? spec.data_path : data,
                         out, w_pt, h_pt, err)) {
            fprintf(stderr, "cinderplot: %s\n", err);
            return 1;
        }
        fprintf(stderr, "wrote %s\n", out);
        return 0;
    }
    if (spec.nhobjs > 0 && spec.nlayers == 0 && !spec.x.col) {   /* matrix (wheatmap) mode */
        dsl_auto_heatmap_legend(&spec);           /* no legend(): the default colour bar */
        if (render_heatmap(&spec, out, w_pt, h_pt, err)) {
            fprintf(stderr, "cinderplot: %s\n", err);
            return 1;
        }
        fprintf(stderr, "wrote %s\n", out);
        return 0;
    }
    /* Only grammar mode reaches here -- track and heatmap modes returned above --
     * and grammar mode touches nothing but the columns named in aes(), the facet
     * variable, and any per-layer y override. Tell the loader, so a wide table
     * costs only the columns actually plotted. A per-layer data= file is read
     * separately and is unaffected, the filter being one-shot. */
    char *needed[5 * MAX_LAYERS + 16];
    int nneeded = 0;
    const AesEntry *aes[] = { &spec.x, &spec.y, &spec.colour, &spec.xend,
                              &spec.yend, &spec.ymin, &spec.label, &spec.size,
                              &spec.shape, &spec.chrom, &spec.group,
                              &spec.linetype, &spec.alpha };
    for (size_t i = 0; i < sizeof aes / sizeof *aes; i++)
        if (aes[i]->col) needed[nneeded++] = aes[i]->col;
    if (spec.pfill.col) needed[nneeded++] = spec.pfill.col;
    if (spec.x.reorder_by) needed[nneeded++] = spec.x.reorder_by;
    if (spec.y.reorder_by) needed[nneeded++] = spec.y.reorder_by;
    if (spec.facet_var) needed[nneeded++] = spec.facet_var;
    if (spec.facet_rowvar) needed[nneeded++] = spec.facet_rowvar;
    if (spec.facet_colvar) needed[nneeded++] = spec.facet_colvar;
    for (int i = 0; i < spec.nlayers; i++) {
        if (spec.layers[i].ycol) needed[nneeded++] = spec.layers[i].ycol;
        if (spec.layers[i].eb_lo) needed[nneeded++] = spec.layers[i].eb_lo;
        if (spec.layers[i].eb_hi) needed[nneeded++] = spec.layers[i].eb_hi;
        if (spec.layers[i].fill_col) needed[nneeded++] = spec.layers[i].fill_col;
        if (spec.layers[i].icept_col && !spec.layers[i].data)
            needed[nneeded++] = spec.layers[i].icept_col;
    }
    if (nneeded) cp_set_needed_cols(needed, nneeded);
    if (spec.label.col) cp_set_text_cols(&spec.label.col, 1);

    DataFrame *df = df_read_csv(spec.data_path, err);
    if (!df) { fprintf(stderr, "cinderplot: %s\n", err); return 1; }
    if (hexbin_apply(&spec, &df, err)) { fprintf(stderr, "cinderplot: %s\n", err); return 1; }
    /* Pass the size through unset. render_plot fits the canvas to the labels
     * when it is, the way heatmap and track modes already size themselves; an
     * explicit --size is never second-guessed. */
    if (render_plot(&spec, df, out, w_pt, h_pt, err)) {
        fprintf(stderr, "cinderplot: %s\n", err);
        return 1;
    }
    fprintf(stderr, "wrote %s\n", out);
    return 0;
}
