---
name: cinderplot
description: Use cinderplot to render a static publication-quality figure — scatter/line/bar/box/histogram/density/tile/errorbar, a clustered heatmap, a genome locus-track view, a Newick tree, a chord diagram, a Venn diagram that lists its items, or an UpSet plot of set intersections — to PDF, SVG or PNG from a CSV/TSV, without R or Python. Also use when the user mentions cinderplot, asks to port a ggplot2 call to it, or hits a cinderplot error. Covers the invocation, the seven modes, the supported grammar, and the behavioural traps.
---

# cinderplot — ggplot2-style figures from a small C binary

`cinderplot` turns a CSV/TSV into a publication-ready PDF using Cairo. One
binary, no language runtime; the only link-time dependencies are Cairo and zlib.
Because the whole figure is a single command-line argument, it composes with a
shell pipeline, a Makefile rule or a tool call without an intermediate script.

Docs and gallery: <https://zhou-lab.github.io/cinderplot/>
Source: <https://github.com/zhou-lab/cinderplot>

## Install and invoke

```sh
conda create -n cinderplot -c zhou-lab -c conda-forge cinderplot   # its own env
conda activate cinderplot     # (conda install ... puts it in the active env)

# or from source: a C11 compiler, Cairo and pkg-config (brew install cairo pkg-config)
git clone https://github.com/zhou-lab/cinderplot && cd cinderplot
make && make install PREFIX=$HOME/.local      # PREFIX defaults to /usr/local
```

The call shape, then two runnable lines (data below):

```sh
# template: cinderplot '<expression>' out.pdf [--size WxH] [--dpi N]
cat data/mtcars_heat.csv | cinderplot 'heatmap(cluster=both)' heat.png   # data on stdin
cinderplot data/mtcars.csv -x hp -y mpg -c cyl -f gear flags.pdf         # shortcut flags
```

**Example data.** The blocks below that read `data/...` run from a clone of
the examples repository, and the genome blocks read `hg38/...` from
[zhou-lab/genomes](https://github.com/zhou-lab/genomes):

```sh
git clone https://github.com/zhou-lab/cinderplot-examples && cd cinderplot-examples
mkdir -p hg38 && for f in seqinfo.tsv.gz cytoband.tsv.gz genes.bed.gz genes.bed.gz.tbi; do
  curl -sL -o hg38/$f https://raw.githubusercontent.com/zhou-lab/genomes/main/hg38/$f; done
```

A block whose input is in neither place starts with a `# template:` comment
giving that file's columns; substitute your own file.

- **The output file is required** — a trailing filename or `-o FILE`. The format
  comes from the extension (`.pdf`, `.svg`, `.png`; anything else is an error,
  and so is writing over the input file); `--dpi` affects PNG only.
- Quote the whole expression in **single** quotes; string literals inside it use
  double quotes. Newlines inside the expression are fine. A column name with a
  space, hyphen or non-ASCII letters goes in backticks (`` aes(`my col`, y) ``,
  R-style); a data path with a space goes in double quotes as the leading token.
- `--size WxH` in inches. A partial `9x` or `x7` auto-fits the other axis.
  Omit it entirely and every mode fits the canvas to its own content.
- `--font FAMILY` sets the figure font in every mode (default Arial); use the
  family name `fc-list` reports. A family the backend cannot find warns on
  stderr and falls back rather than failing the render.
- `--font-size PT` sets the base label size in points for every mode (1..100,
  default 11 — ggplot2's `base_size`). It scales all text together, so text
  size and panel size stop being the same knob (shrinking `--size` was the only
  way before). `theme_*(base_size=PT)` is ggplot2's own spelling and, when
  given, overrides the flag — exactly as `theme_*(base_line_size=)` overrides
  the chrome line-width default. In grammar/heatmap/tree/chord modes the size
  hierarchy (axis title 1.2x, axis text 0.8x of the base) scales from it --
  `theme(axis.text=element_text(size=10), plot.title=element_text(size=12))`
  pins the tick labels and the title in pt (or `size=rel(r)` of the base),
  as ggplot2 does, for a house style of 12 pt titles over 10 pt ticks;
  `plot.title=element_text(hjust=)` places the grammar-mode title (0 = the
  panel's left edge, ggplot2's default; 0.5 centred; 1 right-aligned);
  `axis.title=element_text(size=)` sets the axis titles. The same three
  reach the other modes: in **heatmap mode** `axis.text=` sizes the row and
  column names, `axis.title=` the annotation titles and data labels
  (default base_size, like the legend titles), `legend.text=` the keys and
  colourbar numbers;
  in **track mode** (where every label is otherwise one flat size)
  `axis.text=` sets the row names -- as given, no longer fitted to the row
  height -- and the axis numbers, `axis.title=` the track names and
  row-group labels, `plot.title=` the region title. Lab convention for COO
  figures: `theme_minimal(base_size=12) + theme(axis.text=element_text(size=10),
  axis.title=element_text(size=12), legend.text=element_text(size=10))`.
- `--editable-svg` (with an `.svg` output) writes every label as its own
  `<text>` element with a single x/y — svglite-style, retypable in Inkscape/
  Illustrator, never a per-glyph dx/dy list. A `geom_text()`/`annotate("text")`
  label with hjust 0.5 or 1 is written at its anchor with `text-anchor`, so a
  viewer that sets it in a narrower stand-in font still ends a right-aligned
  label at its value. Superscript axis labels become a
  base + raised-exponent pair; rotated labels carry one `matrix()` transform.
  Set `CINDERPLOT_EDITABLE_SVG=1` in the environment to make it your personal
  default; `--outline-svg` overrides the env var for one render. The tool
  default keeps Cairo's glyph outlines, which render identically without the
  font installed — the trade is portability vs editability. A rasterized
  heatmap body in SVG carries `image-rendering:pixelated` so viewers keep
  its cell edges crisp (cairo drops the nearest-filter hint otherwise);
  smooth-scaled raster point layers are deliberately left interpolated.
- **SVG and PNG get a white canvas** (ggplot2 paints `plot.background`
  white, R's `svg()` a white rect), so a figure stays readable in a
  dark-themed viewer; `--transparent` drops it. PDF keeps no ground — PDF
  viewers draw a white page.
- `--tight` crops the page to what is drawn — marks, labels, legends — with
  no empty margin, in every mode, so a panel drops into a composite without
  hand cropping (`--size` stays the layout budget; the page comes out
  smaller). An SVG keeps its elements and is cropped by its `viewBox`; PDF
  and PNG are replayed onto the cropped page. The box is rounded outward to
  whole points and an editable label counts from its origin over its
  ascent and descent, so a viewer's own font never loses a glyph; up to
  ~1 pt may remain on a side.
- `--dump-spec` prints the desugared expression. It renders as well only when
  the output is given as `-o FILE`; a trailing positional filename is not
  taken as the output, so nothing is written.
- The delimiter is **sniffed from the first line** — a tab anywhere means TSV,
  otherwise CSV. The extension is ignored, except that `.gz` (gzip or bgzip) is
  decompressed.
- Rows dropped for NA, or for non-positive values on a log axis, are reported on
  stderr, ggplot2-style.
- **`data="path"` overrides the leading data source for one object**, so a
  figure can combine several files. It is a keyword, never positional
  (`heatmap("f.tsv", ...)` is an error). Accepted on `heatmap()`, on every track
  verb, and on `geom_point()`/`geom_jitter()`/`geom_line()`/`geom_segment()`/
  `geom_rect()`/`geom_text()`/`geom_label()`; other geoms share the leading
  source. A layer file is read through the top-level `aes()` column names, so
  `aes(x, beta, colour=g) + geom_point() + geom_line(data="smooth.tsv")` wants
  `x`, `beta` and `g` in both files; `geom_text(data="n.tsv")` also wants the
  `label=` column there (the main data then needs it only if another text
  layer draws from it), and `xend`/`yend` may live in a segment file alone.
  **A discrete colour scale is trained over every layer**, as in ggplot2: a
  level found only in a layer file (`mean`, `median`) joins the legend, and
  `levels=` may name it. So a grid of panels is `f1.tsv + heatmap(name="a") +
  heatmap(data="f2.tsv", right_of("a"), name="b")`. A `geom_rect(data=)` file
  holding all four corner columns (x/xend + y/yend) draws one rect per row,
  with a mapped colour/fill read from that file through the same scale as the
  main data; without y/yend it is a region-highlight band spanning the panel
  height. ggplot2's corner mapping works on that layer:
  `geom_rect(data="bands.tsv", aes(xmin=lo, xmax=hi, ymin=-Inf, ymax=Inf),
  fill="grey95")` reads its own columns, and `-Inf`/`Inf` is the panel edge.
  On a discrete axis a number is a slot position (level i at i, per panel
  under free scales), so `lo=i-0.5, hi=i+0.5` on alternate rows draws row
  bands, also under `coord_flip()`. The layer aes() needs data=. A segment's
  `xend` on a discrete x may name a level (`aes(x=type, xend=type, y=q1,
  yend=q3)` from a summary file draws one bar per category); it must be one
  of x's levels, else the segment is dropped with a warning. Every other layer file reads a mapped colour the same way, and takes
  part in training the axes. Under facets, a layer file carrying the faceting
  column is split by it, one panel's rows per panel; a file without that
  column is drawn in every panel, as in ggplot2. With
  `facet_wrap(scales="free_*")` each panel is trained by the layer rows it
  actually draws, so one panel's outsized rows do not stretch the others.
- **`y=col` (or `aes(y=col)`) on `geom_point()`/`geom_jitter()`/`geom_line()`/
  `geom_segment()`** draws that layer against a different y column of the same
  file — a fitted or smoothed value beside the raw one:
  `aes(x, y, colour=g) + geom_point() + geom_line(aes(y=fitted))`. It is the
  one layer-level mapping there is; every other aesthetic goes in the single
  top-level `aes()`.

## Seven modes, chosen by which verbs appear

Mixing them is an error. The distinction is the data model, not the appearance.

### 1. Grammar — `aes()` + `geom_*()`

```sh
cinderplot 'data/upscale_mae.csv + aes(coverage, mae, colour=model) + geom_line() + geom_point()
  + facet_wrap(~panel, levels=c("Loyfer, continuous", "Loyfer, binary",
                                "external, continuous", "external, binary"))
  + scale_x_log10() + scale_colour_manual(values=c("#2a78d6","#eb6834"))
  + labs(title="MAE vs coverage", x="CpGs per cell", y="MAE") + theme_bw()' fig.pdf
```

R's own spelling is accepted too, so a call written from ggplot2 memory runs:

```sh
cinderplot 'ggplot("data/mtcars.csv", aes(hp, mpg, colour=factor(cyl))) + geom_point()' f.pdf
```

`data=` and `mapping=` keywords work, and a trailing `ggsave(...)` is accepted
and ignored (the output path is a command-line argument here).

- **aes**: `x`, `y` positionally, then named — `colour`/`color`/`fill`, `size`,
  `shape`, `group`, `label`, `xend`/`xmax`, `ymin`, `yend`/`ymax`, `chrom`. `shape=` maps a
  **discrete** column to point glyphs (circle, triangle, square, diamond,
  triangle-down, plus) with its own legend, so a scatter can carry two factors
  at once — colour for one, shape for the other. Six levels maximum, as in
  ggplot2: past that the glyphs stop being tellable apart, so it errors rather
  than inventing a seventh. Needs a point layer. A value is a bare column name
  or `factor(col[, levels=c(...)])`; on `x`/`y` also
  `reorder(col, by[, FUN=mean])` (base R: mean by default; `-by` or
  `decreasing=TRUE` sorts largest first) or `fct_reorder(col, by[,
  .fun=median][, .desc=TRUE])` (forcats: median by default), FUN one of mean,
  median, sum, length, max, min. Under a freed facet axis
  (`scales="free_x"`) each panel sorts its own levels by its own rows -- what
  ggplot needs `tidytext::reorder_within()` for.
- `scale_shape_manual(values=c(level=pch, ...))` picks the `aes(shape=)` glyph
  per level by R pch code (16/19/20 circle, 15 square, 17 triangle, 18
  diamond, 25 down-triangle, 3 plus; hollow codes draw filled).
- **filled points: `fill=` and `colour=` as two aesthetics.** Elsewhere fill and
  colour are one aesthetic (one slot; on `geom_boxplot` the key picks body vs
  chrome), but `geom_point(shape=21..25)` -- filled circle, square, diamond,
  triangle, down-triangle -- draws the body from `aes(fill=)` (discrete) and the
  outline from `aes(colour=)` (discrete or continuous), `stroke=` wide (ggplot
  units, default 0.5): `aes(x, y, fill=label, colour=gmeth) +
  geom_point(shape=21, size=2, stroke=0.9) + scale_fill_manual(values=pal) +
  scale_colour_parula()`. Two guides: a fill key and the colour legend or
  colourbar, dropped separately by `guides(fill="none")` / `guides(colour=
  "none")`; `scale_fill_manual()` keys the fill, `labs(fill=)` titles it.
  Without a filled glyph the two keys still collide (an error naming
  shape=21); a continuous fill= is not implemented. `scale_colour_manual()`
  and `scale_fill_manual()` given together each key their own aesthetic. A
  `geom_point(data="other.tsv", shape=21)` layer fills its glyphs from that
  file's fill= column through the same scale, so two point layers can carry
  two legends. On a point, `colour=` and `fill=` constants are the outline
  and the body: `geom_point(shape=21, colour="black", fill="white")` is a
  white dot ringed in black, whatever order they are given in.
- **`aes(linetype=col)`** maps a discrete column to dash patterns on
  `geom_line()`, `geom_smooth()` and `geom_segment()`, in ggplot2's
  `linetype_pal()` order (solid, "22", "42", "44", "13", "1343", "73",
  "2262"; eight levels at most), with its own legend titled by
  `labs(linetype=)` and dropped by `guides(linetype="none")`. Like colour=
  it splits the series. Mapped to the same column as colour=, the two keys
  merge into one of coloured dashes, as in ggplot2. A `geom_segment(data=)`
  file may carry the column alone, and its levels join the scale; a
  `geom_line(data=)` layer takes a constant `linetype=` instead. A layer's
  constant `linetype=` overrides the mapping.
- **`aes(group=col)`** partitions the rows into series for `geom_line()` and
  `geom_smooth()` WITHOUT touching colour or the legend, as in ggplot2 — five
  reconstructions in one colour, each its own line or loess fit, with no
  palette hack. With a discrete `colour=` too, a series is one (colour level,
  group level) pair. The column must be discrete (`factor(col)` for a numeric
  id); it needs a line or smooth layer, and errors beside the stat geoms
  (boxplot, bar, col, histogram, density, tile), which group by colour only.
- **geoms**: `point jitter line smooth col histogram boxplot bar segment rect
  density tile raster hline vline abline text label errorbar linerange`, plus
  `text_repel`/`label_repel`. A repel label that cannot be placed clear of
  the others is dropped with a stderr warning ("N unlabeled data points (too
  many overlaps)"), as ggrepel does, never drawn on top of another.
  Up to 8 layers.
- `geom_density()` with `aes(fill=g)` (or a constant `fill=`) is a filled
  area, as ggplot2 draws it: the fill under the curve, `alpha=` on the fill
  alone, the curve in `colour=` (black). `aes(colour=g)` stays outlines.
- A `geom_text(data="stars.tsv")` (or point/label) layer on a **discrete
  y** places each row at its y level's slot -- the file's y column names
  the levels -- and `nudge_y=` lifts it in rows, so per-row stars stand
  level with ridge or tile rows. Under a `fill=` mapping a text layer needs
  no fill column and adds no glyph to the fill key (ggplot2 draws text
  black).
- `geom_linerange(data="iqr.tsv")` / `geom_errorbar(data=)` draw one range
  per row of a summary file -- the median + IQR bar over jittered points --
  reading the top-level `aes(ymin=, ymax=)` names there (the main data need
  not carry them), on the main data's discrete x slots and facet panels,
  and the ends train the y axis. A y column in the file is optional.
- `geom_density_ridges([scale=1.8][, bw=, adjust=])` is ggridges'
  ridgeline plot: `aes(x, y=group, fill=Type)` with a DISCRETE y, one
  density per y level (and fill group), stacked on the y rows and
  overlapping by `scale` (1 = the tallest touches the row above). As
  ggridges: one joint bandwidth (the mean of each ridge's bw.nrd0), each
  ridge over the data range +- 3 bandwidths, heights scaled to the panel's
  tallest, grey70 fill when unmapped, the top row drawn first. Ridge heights
  match ggridges 0.5 `layer_data()`. `linewidth=` (ggplot units, 0.5
  default) and a constant `colour=` set the outline on both density geoms:
  `geom_density_ridges(alpha=0.7, scale=1.1, colour="white", linewidth=0.3)`.
- `geom_ribbon()` draws the band `aes(ymin=, ymax=)` over x, one per
  `colour=`/`group=` level, filled (grey20 by default, as ggplot2) with no
  outline -- the shaded CI: `aes(x, y, ymin=lo, ymax=hi, colour=g) +
  geom_ribbon(alpha=0.2) + geom_line()`. A mapped colour fills the band
  (the one-slot colour/fill rule of every area geom); its key is the
  translucent band under the line.
- `geom_errorbar([width=])` / `geom_linerange()` draw `aes(ymin=, ymax=)`
  intervals — the mean-and-CI bar chart is `aes(x=factor(g), y=m, ymin=lo,
  ymax=hi) + geom_col() + geom_errorbar(width=0.4)`. `width=` is the cap in
  x-axis units (default 0.9 of the x resolution, as ggplot2). Both follow
  `coord_flip()`, log axes and facets; a bound that is not positive on a log
  axis drops that row with a stderr note. The range may instead be the
  layer's own `aes()` -- the one layer-level mapping beside `aes(y=)` --
  so a scatter carries error bars both ways from one table:
  `aes(x, y, colour=g) + geom_point() + geom_errorbar(aes(ymin=ylo, ymax=yhi))
  + geom_errorbarh(aes(xmin=xlo, xmax=xhi))`. `geom_errorbar(aes(xmin=,
  xmax=))` draws the horizontal bar too (ggplot >= 3.5 infers the
  orientation); `height=`/`width=` sets its vertical cap (default 0.9 of the
  y resolution). The layer ranges train the axes like ymin=/ymax= do.
- **`aes(alpha=col)`** maps a numeric column to opacity over
  `scale_alpha(range=c(lo, hi))` (ggplot2's default `c(0.1, 1)`; `c(0, 1)`
  makes the lowest value invisible, the expression-overlay idiom), with its
  own legend (`labs(alpha=)`, `guides(alpha="none")`). Rows with no value
  are not drawn. `scale_alpha(trans="log10")` (or `"log2"`) maps opacity on
  log(value), the legend keys at the powers (10, 100, 1000, ...); a value
  <= 0 is not drawn -- depth as opacity when counts span decades. Implemented on `geom_point/jitter/tile/raster/hex/rect`; a
  discrete alpha column errors. Colours also take R's `"transparent"` and
  `#RRGGBBAA` / `#RGBA` wherever a colour is accepted (`scale_*_manual`
  values, layer constants, gradients).
- **layer options**: `size=`, `alpha=`, `linetype="solid"|"dashed"|"dotted"`
  (a constant per layer — `geom_segment(data="median.tsv", linetype="dashed")`
  is the dashed-median idiom),
  `arrow=arrow(length=unit(4, "pt"), angle=30, ends="last", type="closed")`
  on `geom_segment()` (main data or `data=`) and `geom_line()` — grid's
  arrow() with ggplot's defaults (0.25 in, 30 degrees, "last", "open";
  ends "first"/"both"),
  `linewidth=` (`size=` is its pre-3.4 alias) on every stroke geom — line,
  smooth, segment, hline/vline/abline, errorbar/linerange, boxplot — in
  ggplot linewidth units (0.5 is `geom_line()`'s default, 1 is
  `geom_smooth()`'s; must be > 0). On `geom_boxplot()` it sets the outline and
  whiskers and the median is drawn at linewidth x `fatten=` (ggplot's 2), so
  `geom_boxplot(linewidth=0.25)` halves every box stroke for a small faceted
  figure — `theme_*(base_line_size=)` thins only the chrome,
  `bins=` (histogram; ggplot2's default binning — right-closed bins whose
  edges sit on the (k+½)·width lattice — so counts match `ggplot_build()`),
  `bw=`/`adjust=` (density, R's `bw.nrd0` scaled by `adjust`; the curve spans
  the x scale's data range as in ggplot2, and `trim=TRUE` stops each group's
  curve at that group's own range),
  `nudge_x=`/`nudge_y=` (text; one number, or `c(...)` with one offset
  per row of the layer's data, as ggplot2 takes a vector, to move single
  labels off a point or arrow; any other length errors),
  `geom_point(raster=TRUE)` — see trap 9 — and
  `geom_boxplot(outlier.shape=NA)` to hide the outlier marks when a jitter
  layer already draws those points.
- **reference lines**: `geom_hline(yintercept=N)`, `geom_vline(xintercept=N)`
  and `geom_abline(slope=M, intercept=B)`. Each takes ONE value per layer, so
  `yintercept=c(10, 20)` is refused — repeat the layer instead
  (`+ geom_hline(yintercept=10) + geom_hline(yintercept=20)`), which is what
  the error tells you to do. **One line per row** is ggplot2's
  `geom_hline(data="lines.tsv", aes(yintercept=y))` (or
  `geom_vline(..., aes(xintercept=x))`; without `data=` the main data's
  column): a row whose file carries the facet column is drawn only in that
  panel, a file without it in every panel, and under `scales="free_y"` each
  panel's axis trains on its own lines -- the decision line at 0 in one facet
  of several.
- `geom_tile(colour="white"[, linewidth=])` strokes each cell's border over
  the mapped fill, and a constant `fill="red"` paints the cells (beating a
  mapped fill), in either order with colour=, as in ggplot2 — the same on
  `geom_hex()` — the thin white separators of a manuscript
  heatmap; linewidth defaults to 0.1. Pair with
  `scale_x_discrete(expand=c(0,0)) + scale_y_discrete(expand=c(0,0))` — or
  the shorthand `coord_cartesian(expand=FALSE)` — to make the panel frame
  hug the tile grid. Discrete expansion measures from the TILE EDGE
  (category ± 0.5), so `c(0,0)` leaves the outer cells full-sized and
  flush, never cut in half; `expand=c(mult, add)` on any scale overrides
  the defaults (continuous 5%, discrete 0.6 from the centre) generally.
- `geom_hex([bins=30][, binwidth=c(x, y)])` is the hex-bin heatmap: it counts
  the points per hexagon exactly as ggplot2's `stat_binhex` (hexbin's
  lattice; bins match `layer_data()`) and fills by `count` (default blue
  gradient; any `scale_fill_*` continuous scale). Each facet bins its own
  points. It replaces the data, so it combines only with constant
  `geom_hline/vline/abline`; a mapped `fill=` and log axes are refused.
- `geom_hex(stat="identity"[, offset=TRUE])` draws one pointy-top hexagon
  per row at (x, y): a gapless spot map (Visium-style). Half-width = the x
  pitch and vertices at +-2/3 of the y pitch, so a staggered grid (odd rows
  already half a cell over, as Visium array coordinates and hexbin centres
  are) tiles with no gap; `offset=TRUE` staggers a square grid first. Fill,
  `colour=` border and `linewidth=` work as on `geom_tile()`, and the axis
  range is trained on the hexagons (both forms). On a square grid the
  hexagons are 15% taller than regular; add `coord_fixed(ratio=0.866)` for
  regular ones.
- `geom_boxplot()` renders `fill=` and `colour=` differently, as ggplot2
  does: `fill=` colours the box body under dark chrome (outline, whiskers,
  median, outliers); `colour=` colours the chrome over a white body.
- `coord_polar([start=])` draws a radar ("spider") chart: the discrete x's
  categories become labelled spokes, y the radius, each colour series a
  CLOSED polyline, with dashed rings at the y breaks (pin them with
  `scale_y_continuous(breaks=c(0.5, 1))` + `ylim(0,1)`). geom_line()/
  geom_point(); bars under polar (pie/rose) error. `colour=` implies the
  series grouping, as in ggplot2; `aes(group=)` partitions further without
  a legend.
- **`geom_tile()` + `coord_polar()` is a dartboard** (a circos-style ring
  plot): the discrete x levels become spokes, the discrete y levels rings
  (first level innermost), one annulus sector per row, filled by the
  `fill=` scale — discrete, continuous, or `scale_fill_identity()` with a
  hex column, which is how rings on different scales share one figure (one
  ring conserved/lost, one a beta, one a purity). `aes(group=col)` gathers
  the spokes into wedges in that column's level order; a spoke in two groups
  is an error. `coord_polar(gap=6)` leaves 6 degrees between wedges (with
  no group=, one gap at `start=`), and the gap centred on `start=` carries
  the ring names. `inner.radius=0.3` leaves an empty hub, coord_radial's
  spelling; `direction=-1` runs counter-clockwise. Spoke names are drawn
  horizontally up to 24 spokes and radially past that; wedge names sit
  outside them; `theme_void()` drops the spoke names. A layer `colour=`
  outlines each tile. Tiles only: no other layer, no facets.
  Ring and spoke order follow their factor levels, not the layer order: set
  them with `y=factor(ring, levels=c(...))` and `x=factor(subtype,
  levels=c(...))` (spokes in wedge order, then e.g. by a value). With ring
  files, `levels=` is checked against the union of the files, so the first
  file need not carry every ring. `scale_x_discrete(breaks=c("A", "B"))`
  names only those spokes (225 radial names are unreadable), and
  `labels=c(B="Bee")` renames them. `coord_polar(leader=TRUE)` sets the
  named spokes as horizontal text in a column each side of the circle, at
  least a text height apart, each joined to its spoke at the ring edge by a
  thin elbow line -- the readable form when chosen spokes sit next to each
  other. The wedge names sit just outside the rings, unless one would land
  on a column name or a leader line (small wedges among named spokes): that
  wedge name joins the side column on its own leader line to the wedge's
  middle, spread with the spoke names. `theme(axis.text=element_text(colour=
  "black"))` colours the spoke, ring and wedge names (default theme grey)
  and draws them even over `theme_void()`, as in ggplot2; `element_blank()`
  drops them. The ring names sit in the gap at
  `start=`; `coord_polar(gap=2, gap.start=26)` widens just that gap
  (default: `gap=`), so the ring names fit without taking angle from every
  other wedge boundary. When a name is wider than the start gap, a warning
  names the `gap.start=` that holds it. The default theme keeps ggplot2's grey panel behind
  the circle; `theme_minimal()` or `theme_void()` clear it.
- **Rings on different scales, ggnewscale's way**: each ring is its own
  `geom_tile(data="ring.tsv", aes(fill=col))` layer (the file carries the
  top-level x/y/group columns too), and `new_scale_fill()` separates the
  scales: the `scale_fill_*()` and `labs(fill=)` given before it apply to
  the rings before it, the ones after to the rings after. Each segment gets
  its own key (a discrete legend or a colourbar) titled by its `labs(fill=)`
  or the column name; one segment cannot mix a discrete and a continuous
  fill. Spokes, rings and wedges are the union over all the files. For now
  this works only for the ring plot (tiles under `coord_polar()`).

```sh
# template: conserved.tsv / beta.tsv / purity.tsv = subtype, ring, value, group
cinderplot 'conserved.tsv + aes(x=factor(subtype), y=factor(ring), group=group)
  + geom_tile(aes(fill=value), colour="white")
  + scale_fill_manual(values=c(conserved="#1b7837", lost="#d9d9d9")) + labs(fill="Signature")
  + new_scale_fill()
  + geom_tile(data="beta.tsv", aes(fill=value), colour="white")
  + scale_fill_viridis(limits=c(0, 1)) + labs(fill="Mean beta")
  + new_scale_fill()
  + geom_tile(data="purity.tsv", aes(fill=value), colour="white")
  + scale_fill_distiller(palette="Reds", direction=1) + labs(fill="Purity")
  + coord_polar(gap=6, inner.radius=0.3) + theme_void()' -o fig2b.svg --size 8x6.5
```

```sh
printf 'sp,ring,v,grp\nA,inner,0.2,g1\nA,outer,0.9,g1\nB,inner,0.5,g1\nB,outer,0.4,g1\nC,inner,0.7,g2\nC,outer,0.1,g2\n' > dart.csv
cinderplot 'dart.csv + aes(x=factor(sp), y=factor(ring), fill=v, group=grp)
  + geom_tile(colour="white") + coord_polar(gap=8, inner.radius=0.3)
  + scale_fill_viridis()' -o dart.svg --size 5x4
```
- `annotate("text", x=, y=, label=[, colour=][, size=][, hjust=][, vjust=])`
  places one literal mark, ggplot2's verb. On a discrete axis `x=`/`y=`
  take a level name: `annotate("text", x=1.1, y="HCC", label="***")` sits on
  the HCC row. Text `size=` here is in **pt** (default the axis-text size),
  unlike `geom_text(size=)`, which reads ggplot2's mm (3.88 default; 3.5 mm
  = 10 pt). Also `"segment"` (x/y/xend/yend)
  and `"rect"` (xmin/xmax/ymin/ymax; colour= sets the fill, default grey85),
  and `"point"` (x/y only; a filled dot, `size=` in geom_point units, default
  1.5 — the operating point on a ROC curve).
  `annotation_raster("img.png", xmin=, xmax=, ymin=, ymax=)` (ggplot2's,
  with a PNG path for the raster) embeds an image at those data coordinates,
  over the grid and under every layer -- spots on a tissue photo, as
  Seurat's SpatialFeaturePlot. `-Inf`/`Inf` mean the panel edge; the image
  stays upright under `scale_y_reverse()` (ggplot2 draws it at min/abs of
  the box), so a grid with y = 1 on top keeps the photo the right way up.
  `interpolate=TRUE` smooths it (default nearest, as ggplot2);
  `greyscale=TRUE` and `alpha=` grey and fade it under coloured spots. One
  per figure; not under coord_flip()/coord_polar() or outside grammar mode.
  `hjust`/`vjust` anchor the text as in ggplot (0.5 default = centred on the
  point; `hjust=0, vjust=0` starts the text at x and rests it above y — the
  reference-line-label placement); vjust takes 0/0.5/1. `angle=` rotates the
  text (degrees CCW), with hjust applied in the rotated frame — the standing
  per-bar label; vjust with angle errors. `geom_text(angle=, hjust=)` takes
  the same; the `aes(label=)` column prints as written in the file, so a
  pre-formatted `0.10` stays `0.10` even though the column reads as numbers,
  and a `\n` (backslash, n) in a label cell breaks the line, as `"\n"` in an R
  label does (readr's `write_tsv` writes a real newline unquoted, which no
  TSV reader can split, so write the two characters);
  `geom_text()`/`geom_label()` take `vjust=` in ggplot2's units
  (any value: 0 rests the text on y, 1 hangs it below, `vjust=-0.6` lifts a
  value label clear of the dot at y, whatever the y range) beside `nudge_y=`
  in data units; `geom_label()` and the repel geoms refuse rotation (the box does
  not rotate; repel measures unrotated extents). Tilted axis TICK labels are
  a different verb: `scale_x_discrete(angle=45)`, and crowded discrete labels
  already auto-rotate; `scale_x_discrete(breaks=c(...), labels=c(...))`
  labels only the named levels and renames them,
  `scale_x_discrete(limits=c(...))` / `scale_y_discrete(limits=c(...))` set a
  text axis's order (it otherwise sorts alphabetically, as ggplot2 does), drop
  rows at unlisted values (reported on stderr) and keep an empty slot for a
  listed value with no rows, and
  `theme(axis.text=element_text(colour="black"))` recolours the axis text
  (`element_blank()` drops it; `axis.text.x=` / `axis.text.y=element_blank()`
  drop one axis's labels -- the bottom / left axis as drawn, also under
  coord_flip -- and the room they took, so hundreds of unlabelled probe IDs
  do not stretch an auto canvas). Marks take
  part in scale training, work on log axes and under coord_flip, repeat the
  verb for several, and draw OVER the geoms (a shading rect behind points is
  not expressible yet). The usual use: labelling a geom_hline() reference.
- **`geom_smooth(se=FALSE, span=[, linewidth=])`** fits a LOESS (local quadratic,
tricube weights) per series — colour level, and `aes(group=)` when given — per
panel: the points-plus-trend idiom for a noisy
signal. `span=` is the fraction of the data in each local fit, default `0.75` as
in ggplot2. **Treat the default as a starting point, not an answer**: over a
wide window it will flatten real structure into one broad arc. On a genomic
trace `0.1`–`0.15` keeps the per-CpG detail while still showing the trend. **`se=FALSE` is required**:
ggplot2 defaults it to `TRUE`, the confidence ribbon is not implemented, and
drawing the line without saying so would show less uncertainty than you asked
for.

**`geom_jitter(width=, height=, size=, alpha=, seed=)`** is `geom_point()`
  with a random offset, layerable over `geom_boxplot()` — the usual
  box-plus-observations figure. On a discrete axis plain points stack on the
  category centre, so 400 look like 40. `width=`/`height=` are half-ranges in
  data units (so on a discrete axis `width=0.2` spans a fifth of the slot each
  way; default `0.4`). **Two deliberate deviations from ggplot2**: vertical
  jitter defaults to **0**, because y is usually a measured value and moving it
  invents data — pass `height=` for ggplot's behaviour; and the offset is
  **deterministic**, keyed off the row, so a figure regenerates identically.
  `seed=` picks a different arrangement.
- **scales**: `scale_x_log10()` `scale_y_log10()` `scale_x_log2()` `scale_y_log2()`
  (each takes `limits=c(lo,hi)` in data space, and `breaks=c(...)` /
  `labels=c(...)` / `expand=` as the continuous scale does: breaks are data
  values, `breaks=c(100, 1000), labels=c("100", "1k")`; given breaks drop the
  2..9 log tick marks. Reach for log2 when the variable
  was *sampled* at powers of two — a coverage or subsampling ladder: log10 spaces
  those points correctly but its 10^k ticks land between the rungs you measured.)
  `scale_x_reverse()` / `scale_y_reverse()` (or `scale_*_continuous(trans=
  "reverse")`) run a continuous axis high to low -- y = 1 at the top of a
  spatial grid map, as the tissue image has it -- with the continuous
  scale's arguments; `limits=c(12, 0)` (ggplot2's order) or `c(0, 12)` both
  work. `trans="log10"`/`"log2"` are the log scales' other spelling. A
  discrete axis, a reversed log axis, coord_polar(), and heatmap/track
  modes refuse it.
  `scale_*_continuous(labels=percent,
  labels=c("..."), limits=, breaks=c(...))` — `labels=c(...)` is explicit tick
  text paired 1:1 with `breaks=c(...)` (mismatched lengths error), so a
  category label row can BE a numeric axis. The continuous fill/colour
  scales (gradient, viridis, parula, distiller, ...) take the same
  `breaks=c(...)` / `labels=c(...)` for their colourbar, in every mode:
  `scale_fill_gradient(limits=c(0,5), breaks=c(0,5), labels=c("0",">=5"))`
  marks a capped scale. `labels=` needs `breaks=` of the same length.
  `xlim()` `ylim()`
  `scale_*_manual(values=c(...))`
  `scale_(fill|colour)_distiller(palette="YlOrBr"[, direction=][, limits=])` —
  any named ColorBrewer sequential/diverging ramp (YlOrBr, YlGnBu, Blues,
  Greys, RdBu, Spectral, ...), stops taken verbatim from RColorBrewer.
  `direction` follows ggplot2: the default -1 puts the LIGHT end at high
  values; `direction=1` reads the palette as printed (light low, dark high),
  which is usually what a light-to-dark manuscript figure wants.
  `scale_(fill|colour)_brewer(palette="Set2")` — a qualitative Brewer set for
  a discrete aesthetic (Set1/2/3, Dark2, Paired, ...); errors when the factor
  has more levels than the set has colours. Each errors if handed the other
  kind of palette, because a sequential palette's n-class subsets are not its
  first n colours.
  `scale_(fill|colour)_identity()` — the mapped column's values ARE the
  colours (names or #RRGGBB); no legend, and a non-colour value errors. The
  stopgap when one figure needs several colour meanings across facets.
  `scale_(fill|colour)_*()` continuous palettes: `viridis magma inferno plasma
  cividis rocket mako` (perceptually uniform; `cividis` is also colour-blind and
  greyscale safe), `parula` (the lab default for methylation beta), `turbo` (a
  rainbow without `jet`'s false banding), `coolwarm`/`bwr` (diverging —
  `coolwarm`'s grey midpoint survives print where `bwr`'s white does not), `jet`
  (legacy, banding is an artefact), plus `gradient`/`gradient2` for your own
  endpoints and `gradientn(colours=c("#000033", "#2255aa", "#faf9cf"))` for
  n of them (evenly spread, or at `values=c(0, 0.8, 1)`; 2 to 64 colours).
  Every continuous colour scale (and `scale_*_distiller`) takes
  `trans="log10"` (or `"log2"`): colours by log(value), colourbar ticks at
  the powers labelled in data units (1, 10, 100, ...), a value <= 0 painted
  `na.value=` (default grey) -- a per-spot count map. Grammar mode only.
  `scale_x_genome("seqinfo.tsv.gz")`, `ideogram("cytoband.tsv.gz")`.
- **also**: `facet_wrap(~v[, levels=][, scales=][, space=][, ncol=][, nrow=])`,
  `facet_grid(row ~ col[, scales=][, space=])` (order a side in the formula,
  as R does: `facet_grid(factor(Cancer, levels=c(...)) ~ factor(Type,
  levels=c(...)))`), `coord_flip()`,
  `coord_fixed([ratio=1][, expand=FALSE])` / `coord_equal()` (one y unit =
  ratio x units on the page, e.g. square spatial-map tiles; the auto canvas
  fits the panel, a `--size` of another shape centres it; fixed scales only),
  `theme(aspect.ratio=r)` (every panel box r times as tall as wide whatever
  the data ranges, so it works under `scales="free"` -- the square tSNE/UMAP
  facet; coord_fixed() wins when both are given; grammar mode only),
  `guides(colour="none")`
  (per aesthetic: `guides(size="none")` keeps the colour key; `--no-legend`
  and `theme(legend.position="none")` drop them all), `labs()`/`xlab()`/`ylab()`/`ggtitle()` — `labs()` also
  takes `subtitle=` (under the title), `caption=` (bottom right), and
  `shape=`/`size=`/`linetype=` (those legends' titles, which otherwise print the `aes()`
  text, `factor(call)` and all) — and
  `theme_{gray,bw,minimal,classic,void,linedraw,light,dark,few}()`. Every
  theme selector takes `base_line_size=` (ggplot's own argument): the width
  of the chrome lines — border, axis line, grid, ticks, heatmap/track
  frames — where 0.5 is the ggplot2 default and 0.25 gives half-weight
  axes; data strokes are untouched. `CINDERPLOT_BASE_LINE_SIZE=0.25` in the
  environment makes it a personal default; the spec argument overrides it.
  It also takes `base_size=PT` (ggplot's base font size, default 11): the same
  knob as `--font-size`, and the spec value overrides the flag. The presets
  themselves are grammar-mode: in heatmap and track modes only
  `theme_*(base_line_size=)` and `base_size=` apply (a bare preset errors),
  chord mode refuses `theme_*()` altogether, and tree mode takes only
  `base_size=` (no panel chrome to weight).
- `annotation("meta.tsv"[, column="ighv"])` draws a categorical metadata band
  under the panel — one chip per x category (bar-width, so chips align under
  stacked `geom_col()` bars), with its own palette and its own legend block,
  so cohort metadata stops riding the fill scale and polluting its legend.
  The file's first column names the x categories; `column=` picks the value
  column (default: the last). Needs a discrete x; a category with no row
  warns and draws in the missing-value grey; repeat the verb to stack
  several bands. Each band takes its own colours with `values=` or
  `palette=`, exactly as in heatmap mode (below). `axis="y"` keys the band
  on a discrete y instead: the file's first column names the y categories and
  the band sits beside the panels, between the y labels and the cells
  (`side="right"` puts it right of the last panel column); it needs a shared
  y (no free_y) and no coord_flip(). `show.legend=FALSE` drops a band's key,
  e.g. when the band repeats the axis labels and the main legend needs the
  room. Placements (`left_of()` etc.) are heatmap-mode and error here.
  Beside a heatmap() a band has no key unless a legend() names it, so
  `show.legend=FALSE` there keeps a bare legend() off it; `axis=` and
  `side=` still error. A one-hot side matrix (an 18-state ChromHMM yes/no
  table) is one call: `annotation("states.tsv", columns="all", right_of("m",
  width=0.02), values=c(yes="#000000", no="#F2F2F2"), name="hmm")` draws a
  band per column after the key (or `columns=c("EnhA1", "TssA")` for a
  subset), edge to edge, sharing values= and the width, each titled by its
  column -- on end under a vertical band, beside a horizontal one -- and
  read in the listed order on any side. `name=` goes to the outermost band,
  so `right_of("hmm")` places the next object after the block. Not with
  `column=` or `title=`; each band counts toward the 32-object cap.

`ncol=`/`nrow=` fix the grid shape; give both and a grid too small for the
panels is an error. Worth reaching for whenever the panels cross two factors —
the automatic shape wraps 8 panels 3-per-row, which puts the pairs you meant to
compare in different rows, and `levels=` cannot fix that because it controls
order and not wrap width.

A facet level containing `\n` (the two characters, since a TSV cell cannot hold
a raw newline) breaks its strip into lines, as `"\n"` in a ggplot2 strip label
does, and the strip row grows to the tallest label. This is the place for
per-panel statistics (`"ESCA: Squamous-\nR2 adj. 0.83, FDR 6e-10"`), which
never collide with the data. Layer files still match the panel by the level
as written. In `levels=` write the level either way: `"A\nB"` (a DSL newline)
and `"A\\nB"` both match the cell `A\nB`, as they do in every `levels=`.
facet_grid's rotated row strips stay single-line.

`facet_wrap(scales=)` takes `fixed` (default), `free_x`, `free_y`, `free`,
or `free_colour`, or a list of them -- `scales=c("free", "free_colour")`
frees the axes AND the colour scale. `free_colour` frees the COLOUR scale per facet (no ggplot2
equivalent; patchwork territory): each facet builds its own discrete palette
from its own rows and gets its own legend block titled by the facet name,
placed directly under its panel when the facets sit in one row (multi-row
grids stack the blocks in the right margin). A CONTINUOUS colour works too:
each facet trains its own range and gets its own colourbar (so a 0.7-2 %
panel is not flattened by a 73-87 % one; `limits=` on the scale still pins
them all). For a discrete colour/fill:
named `scale_*_manual(values=)` maps per level, positional lists and brewer
sets apply per facet. The use: one figure, same points, three colour
meanings. A continuous colourbar (one, or one per facet under free_colour)
takes `guides(colour=guide_colourbar(direction="horizontal", barwidth=6,
barheight=0.5))`: flat with the labels underneath, the compact bar to put
under a facet; barwidth=/barheight= are in lines (14.4 pt) or `unit()`, and
size a vertical bar too (default 12 x 80 pt; horizontal 80 x 10) -- the
`coord_polar()` ring bars, the heatmap legend() bars and the track
colourbar as well: `guides(fill=guide_colourbar(barheight=unit(60, "pt"),
barwidth=unit(9, "pt")))` (a standing bar is barheight long, a flat one
barwidth; the heatmap/track default is 28 x 4 mm). A heatmap side legend
(`right_of`/`left_of`) takes `direction="horizontal"` too: the bar lies flat
under its title, labels beneath. Heatmap legend titles follow
`theme(legend.title=element_text(size=))`, and a standing bar's title clears
the top break's label, which is centred on the bar's end.
`guide_colourbar(label.theme=element_text(size=10))` sets the bar's tick
labels apart from `legend.text=` (grammar mode), ggplot2's spelling.
`guides(colour=guide_legend(ncol=N))` folds a long discrete legend
over N columns, column-major; `nrow=N` caps the rows instead;
`reverse=TRUE` flips the key order without touching the factor (the stacked
`geom_col()` legend read top-down), and under
free_colour each block then derives its own column count (a 4/6/10-level trio
with nrow=6 folds only the 10). Without either, blocks now AUTO-fold to as
many columns as fit their panel's width. `labs(colour="")` drops the block
titles when they would duplicate the strips, and
`theme(legend.position="inside", legend.position.inside=c(x, y))` anchors
each block inside its own panel at those npc coordinates (default lower
right) — no legend row at all, the manuscript ladder-panel look. The same
theme() pair places a single unfaceted legend inside its panel;
`theme(legend.position="bottom")` puts every guide in one row under the x
title, each title left of its keys and a colourbar horizontal, as ggplot2
lays it out (`"right"` is the default).
`theme(legend.title.position="top")` (or
`guide_legend(title.position="top")`) keeps a bottom legend's title above
its keys, and `"left"` puts a right legend's title beside them; `"right"`
and `"bottom"` error. A `"\n"` in a legend title
(`labs(colour="MethScope-\npredicted")`) sets two stacked lines. Every other
theme() key still errors (presets only) except the legend key cell:
`theme(legend.key.size=unit(10, "pt"))` (or `legend.key.height=`/
`legend.key.width=`; units pt, mm, cm, in, lines) and
`theme(legend.key.spacing.y=unit(0, "pt"))` for the gap between key rows
(2.2 pt default). A key row is never shorter than its label, as in ggplot2,
so 9 pt keys under 12 pt labels no longer overlap. The default key is 17.3 pt -- ggplot2's 1.2 lines, which
does NOT shrink with `base_size` (in ggplot either) -- so a `base_size=7`
figure with a long legend wants `legend.key.size=unit(10, "pt")`.
`theme(strip.text=element_text(size=8))` sets the facet strip text in points
(`size=rel(1)` = base_size; ggplot's default is rel(0.8)), and the strip grows
to fit; `strip.text.x` is the top strips, `strip.text.y` facet_grid's row
strips. `face="bold"`, `colour=` and `hjust=` (0 = the strip's left edge,
inset by the strip padding; 0.5, the default, centred) style them too;
`theme(strip.background=element_blank())` drops the strip box, leaving the
label over the panel. The same element sets venn()'s set titles (size=,
face=; bold at 1.33 x base by default), and the same element
styles a `coord_polar()` ring plot's wedge names (its facets):
`theme(strip.text=element_text(face="bold", size=11))` sets them apart from
the spoke names; a larger wedge name that would clash with another, a
column name or a leader line moves into the leader column. `theme(legend.text=element_text(size=10))` (or `rel(r)`) sets the
legend label text the same way: the discrete keys, the colourbar and size
legend breaks, venn()'s glyph key, and the heatmap/track legend() keys and
colourbar numbers. `theme(legend.title=element_text(size=))` sizes the guide
titles (default base_size). Only `size=` is implemented in element_text()
there. Any layer takes `show.legend=FALSE`, which keeps its key glyph out of
the legend (an errorbar under points keyed by colour); a layer that SETS the
keyed aesthetic (`geom_text(colour="black")` under `aes(colour=g)`) adds no
glyph either, as ggplot2 decides. A
freed axis is trained per panel; the axis you did not free stays shared. On a
discrete axis a panel drops the categories it has no rows for and renumbers the
rest, so column 3 means a different thing in each panel — that is ggplot2's
`drop = TRUE`. Histograms re-bin per panel under `free_x`, so bin widths differ
between panels. `scale_x_genome()` cannot be freed (use `regions()` in track
mode for several windows).

`facet_grid(rowvar ~ colvar)` is the two-way grid: the row variable's levels
become panel rows, the column variable's become panel columns, and **every
(row, column) combination gets a panel, including the ones the data never
uses** — which is the reason to ask for a grid rather than a wrap, since the
gap is the finding. Column strips run along the top, row strips down the
right (rotated, ggplot2-style), and the axes sit only on the outer edges: the
y axis on the left column, the x axis under the bottom row. Either side may
be `.` — `facet_grid(. ~ col)` is one row of panels, `facet_grid(row ~ .)`
one column. `scales=` takes `fixed` (default), `free_x`, `free_y` and `free`
with ggplot2's facet_grid meaning: a freed x is shared down a COLUMN and a
freed y across a ROW, so the axes stay on the edges. The shape is the two
level counts, so `ncol=`/`nrow=` are refused; so are `levels=` (use the
factor order) and `scales="free_colour"` (a facet_wrap extension).

`space=` (`fixed` default, `free_x`, `free_y`, `free`) on either facet sizes
the panels by their axis range, ggplot2's `space=`: with `scales="free_x",
space="free_x"` a panel of 11 boxes is drawn wider than one of 4 and every box
gets the same width. It changes nothing unless the matching axis is also freed
(fixed ranges are equal). ggplot2's facet_wrap honours it only for one row
(`free_x`) or one column (`free_y`); here a multi-row facet_wrap sizes each
ROW's panels by their own ranges, so a 2x3 wrap can be 11:4, 11:4 and 12:12
(panels in different rows then no longer line up in columns -- under free
scales every panel has its own axes anyway). facet_grid keeps aligned columns,
as in ggplot2. A multi-row `free_y` sizes rows by their tallest panel. A freed x axis is drawn under every
row and each row's axis takes the height of its own labels (rotated or
not), so a row of short labels does not keep the longest's band. Under `coord_flip()` `free_x` follows the horizontal
axis.

Crowded discrete tick labels **rotate automatically** (45°, then 90°) when the
measured labels do not fit the panel. Override with `scale_x_discrete(angle=N)`
or `scale_y_discrete(angle=N)`, `0..90`; `angle=0` forces horizontal.
`scale_x_continuous(angle=N)` leans a numeric axis the same way (never
automatically) — the case of category names put on a numeric x with
`breaks=`/`labels=c(...)`. Only the bottom axis leans: `scale_y_*(angle=)`
is an error unless `coord_flip()` puts y at the bottom. In heatmap mode
`scale_x_discrete(angle=N)` leans the column names (default: on end, 90°),
each name ending at its column, as ggplot2's `axis.text.x` `angle=, hjust=1`.

There is **no category limit** on a discrete axis. Omitting `--size` fits the
canvas to the figure (panels, categories, label lengths) rather than defaulting
to 6x4; an explicit `--size` is always honoured as given.

### 2. Heatmap — a matrix with clustering, anchor-placed objects

```sh
# template: groups.tsv = sample, diagnosis (one row per heatmap row name)
cinderplot 'data/mtcars_heat.csv + heatmap(name="m", cluster=both, rownames=right)
  + dendrogram(top_of("m"))
  + annotation("groups.tsv", column="diagnosis", left_of("m"), name="dx")
  + dendrogram(left_of("dx"))
  + legend(right_of("m"))
  + scale_fill_gradient2(low="#2166ac", mid="#f7f7f7", high="#b2182b")' out.pdf
```

Input is a **wide matrix** (first column may be row names). Placements are
`top_of` / `beneath` / `left_of` / `right_of`, each taking an anchor name plus
`pad=`/`width=`/`height=` (both size keys work on any placement — the one the
placement would otherwise inherit from its anchor included). **Their unit is a
fraction of the first heatmap**: `height=` of its height, `width=` of its
width, not inches. So `top_of("m", height=0.03)` is a thin bar, and
`height=0.15` on a 6-inch-tall heatmap is about an inch. The sizes go inside
the placement; a bare `annotation(..., height=0.03)` is an error saying so.
The first placed object must be a `heatmap()`.
`rownames=` takes `left|right|none` and `colnames=` takes `top|bottom|none`
(`off`/`hide` also read as `none`); **both default to none**, so a heatmap with
no `colnames=` renders that axis unlabelled. Long names under a fixed
`--size` that cannot hold them still render. The heatmap body keeps 15% of the
axis and the names run off the edge. A stderr warning gives the width they
want and a `--size` that fits, so give that size, shorten the names, or set
`rownames=none`. Clustering is hclust ward.D2,
matching R. `annotation()` takes `column=` to pick
which column colours the bar (default: the last). Its rows are matched to the
matrix by the first (name) column when that column is text and every name is
found; a file with no name column is taken in matrix order, and a partial match
is an error naming the first unknown key. **Each categorical band owns its
palette**, as ComplexHeatmap's `col = list(...)` gives one per annotation:
`values=c(AML="#e41a1c", APL="#ff7f00")` keys colours by level (a level
left out warns and draws NA grey), `values=c("#e41a1c", "#ff7f00")` assigns
them in level order (fewer colours than levels is an error), and
`palette="Set2"` takes a qualitative ColorBrewer set, and
`values="colours.tsv"` reads (level, colour) rows from a file — no cap, for a
200-level Cancer Type band. With none of these, a band uses the default hue
ramp, so several bands repeat the same colours for unrelated levels.
`scale_fill_manual()` colours the heatmap, not the bands. **A numeric band**
draws viridis by default; `palette=` takes any ramp (`bwr`, `parula`,
`magma`, ... or a ColorBrewer ramp such as `RdBu`, listed low to high) and
`values=c("#2166ac", "white", "#b2182b")` spreads 2–12 colours over its range
(ggplot2's `gradientn`). `limits=c(0, 1)` pins a numeric band's ramp to that
domain, as `scale_fill_*(limits=)` does the heatmap's: the white middle of a
blue-white-red band then sits at 0.5 whatever the data span, values outside
squish to the ends, and two bands can share one ramp. A qualitative set on a
numeric band, or a ramp (or `limits=`) on a categorical one, is an error
naming the mismatch.
`title.side=left` (or `right`) puts a horizontal band's `title=` beside it at
the row-name size, wheatmap's `label.side="l"`, so a stack of thin bars stays
compact; the default sits it above. On a thin vertical band (`right_of`/
`left_of`, a one-hot side matrix) `title.side="bottom"` stands the title on
end under it, reading upward with its end at the band, and `title.angle=90`
does the same above it (ComplexHeatmap's `annotation_name_rot=90`); flat
titles over 18 such bands ran together. On end below the band is the default
for a vertical band's title, as ComplexHeatmap names row annotations; give
`title.side="top"` for a flat title above it. Size them with
`theme(axis.title=element_text(size=))`. An unanchored `legend()` keys the
object before it unless that band says `show.legend=FALSE`; then it keys
the heatmap. A long band drawn as vectors emits one
rect per run of equal colour, not one per cell, so a 2000-row bar in two
blocks is two shapes in the SVG. A side title sits in its band's own row:
a `left_of` row annotation still hugs the matrix (the title shares no rows
with it), and the canvas margin grows for a title that reaches past the edge.
`labels=data` on a categorical band writes each run's level name beside it,
in the level's colour, joined to the run by a short leader (wheatmap's
`label.use.data`): to the side of a `left_of`/`right_of` band, and above a
`top_of` (below a `beneath`) band, centred on the run. Labels too crowded
for their runs are spread apart by their measured widths and the leaders
lean to reach them; the label band is reserved, and a `title=` above the
band moves up to clear it. `label.angle=90` stands a horizontal band's labels on
end (ComplexHeatmap's `column_title_rot=90`), shrinking them toward 4pt when
the runs are too narrow to hold one line each, so forty runs read as forty
labels; `label.colour="black"` sets the text ink (default: each level's own
colour, which is unreadable for light hues), the leader keeping the run's
colour. `label.size=10` fixes the label size in pt instead: nothing shrinks,
and labels the runs cannot hold spread across the whole figure width on
longer leaders that fan out (journals need 8 pt or more; ggrepel's
`direction="x"`). `label.min.size=8` keeps the shrink but stops it at 8 pt,
then spreads the same way. Give one or the other. If the labels need more
than the figure width, cinderplot warns; widen `--size` or lower the size.
**A heatmap with no `legend()` is keyed automatically**, as in
ComplexHeatmap: the first `heatmap()` gets a colour bar (or key) on its
right, titled by its `name=` (or `labs(fill=)`); `--no-legend`,
`guides(fill="none")` or `theme(legend.position="none")` drop it, and any
`legend()` replaces it. An annotation may be anchored
by its data column name, e.g. `legend(right_of("diagnosis"))`. **One object per
slot**: a second `left_of("m")` errors and says which object holds the slot —
chain the next one off that object (`dendrogram(left_of("dx"))`), as the
example above does; legends are exempt and stack. The `right_of`/`left_of`
legends stack down that side, centred on the canvas, in spec order; **a
stack taller than the canvas wraps into further columns**, outward
(ComplexHeatmap's packing), so the figure keeps the matrix's height and
grows wider instead — or, under a fixed `--size` width, the panel narrows.
Only a single legend taller than the canvas cannot wrap: auto-fit grows the
height for it, and a fixed `--size` keeps its size and warns.
A **discrete key may lie flat**: `legend(beneath("band"))` or `top_of(...)`
lays the swatches in a grid under (or over) the figure, as wide as its
target, filled row by row (ComplexHeatmap's horizontal legend;
`theme(legend.position="bottom")` in ggplot2). The column count is as many as
fit the target's width; `ncol=` or `nrow=` fixes it. The margin, and an
auto height, grow by its rows; a grid wider than the canvas widens an auto
width, and warns under a fixed `--size`. A **side key** (`right_of`/`left_of`)
taller than the canvas wraps within itself into columns, filled down then
across as ggplot2's `guide_legend(ncol=)` does; `ncol=`/`nrow=` fix its
shape too. Under a fixed width a key may take at most half the figure, past
which it keeps fewer columns and warns. `ncol=`/`nrow=` on a colourbar is an
error. A legend's block (title, bar or
swatches, and their labels) always sits OUTSIDE that side's row names and
`title.side=` band titles, its edge meeting the label gutter, so a
`left_of` legend never overprints `rownames=left`.

`labs(x=)`/`labs(y=)` name the axes (the y title runs up the left edge,
centred on the body; one longer than the canvas grows an auto canvas and
warns under `--size`); `labs(title=)` titles the figure, and
`title=` on a placed object names *that panel* — which is how a stack of
`heatmap()`s gets per-panel labels. Booleans accept `TRUE`/`FALSE` as well as
`on`/`off`.

`aspect=` couples the figure's two dimensions so the **matrix** comes out at
that ratio — `aspect=1` makes the matrix square, which for a non-square matrix
means oblong cells (it is the matrix's shape, not a cell's). It chooses the plot
dimensions, so it works with no `--size` or a partial one (`--size 6x` fixes the
width and derives the height); with a full `--size` both proportions are already
set and it errors rather than being ignored.

`box=on` frames the cells and only the cells — the row/column names stay outside
it. `box="grey40"` sets the colour and implies on. Off by default; works on
`heatmap()` and `annotation()`. (`matrix()` tracks are always framed.)

`grid=` strokes the separators *between* cells, so a row can be traced across a
near-white matrix — same spellings as `box=` (`on`/`off`, or a quoted colour
that implies on; default grey70). It drops itself with a stderr warning when
cells fall under ~4pt, where the lines would out-ink the fills.

`labels=on` prints each cell's value — the confusion-matrix / parameter-grid
staple (`geom_tile() + geom_text(aes(label=))`). One font size is fitted to the
cells, and each number switches black/white against its fill's luminance; under
4pt of text the labels drop with a warning. NA and empty cells take
`na.value` and print no label. Numbers print to three significant digits
(0.10 as `0.1`); `label.format="%.2f"` gives them a fixed format instead
(ComplexHeatmap's `sprintf()` in `cell_fun`): exactly one `f`/`e`/`g`
conversion, `%%` for a literal percent sign.

`highlight("row","col"[, colour="red"][, name="m"])` draws a bounding box on one
cell, addressed by its row and column names (so clustering cannot move the box
off the intended cell); an unknown name errors. Repeat the verb for several
cells; `name=` picks the heatmap when the figure has more than one. A
**block** is `highlight(rows=c("Epith-", "Epith_NoHepaKidney-"), cols=c("EKVX",
"NCI-H23"), colour="#0000FF", linewidth=1)`: one outline round the rectangle
from the first to the last named row and column as displayed (after
clustering), ComplexHeatmap's `decorate_heatmap_body` + `grid.rect`.
`linewidth=` is in ggplot units (1 is about 2 pt; default 1) on either form.
(The track form of the same verb boxes a `matrix()` track row — see mode 3.)

`scale_fill_*(limits=c(lo,hi))` pins the fill domain, so several figures (a
multi-page grid, say) share one ramp; out-of-range values squish to the ends
and the colourbar shows the pinned range. A track-mode `matrix()` (mode 3)
honours it too: its 0..1 beta domain becomes the limits, so
`scale_fill_parula(limits=c(0,0.4))` spreads a 5hmC track over the ramp.
`scale_fill_*(na.value="white")` (ggplot2's argument, on the continuous fill
scales and distiller) paints missing cells that colour instead of grey.

`colsplit="grp"` / `rowsplit="lin"` on `heatmap()` split it into blocks:
each names a categorical annotation on that heatmap (its `name=` or column;
`top_of`/`beneath` for columns, `left_of`/`right_of` for rows), and a white
gap of `gap=` points (default 2) is drawn at every change of its level, across
the heatmap and every band stacked with it — ComplexHeatmap's
`column_split` + `column_gap`. The gap covers the edges of the cells beside
it rather than moving them, so it suits many narrow columns. **On a
clustered axis** (`cluster=both`, or `cols` for `colsplit=` / `rows` for
`rowsplit=`) each block is clustered on its own, in the annotation's level
order — ComplexHeatmap's `column_split` with `cluster_column_slices = FALSE` —
and a `dendrogram()` on that axis draws one tree per block on a common height
scale. On an unclustered axis the input order is kept: order the columns by
the group first, or a level that falls in two runs gets two blocks and a
warning.

`cluster=` takes `rows cols both none diagonal symmetric` (`off` = `none`). The
last two are for a **confusion matrix**, where the axes share a vocabulary and
the diagonal is the point: `cluster=both` orders the axes independently and
destroys it, so use `diagonal` (columns follow the row names, no clustering) or
`symmetric` (cluster the rows, then the columns follow them — related classes
group *and* the diagonal survives). Both need row names, and columns no row
claims are appended in input order.

**Discrete fill.** A matrix whose cells are **text** (a mutation/call matrix, a
label grid, a per-sample class assignment) is categorical: each distinct value
gets a colour, and `legend()` draws a key — one swatch and label per level —
instead of a colourbar. Nothing has to be said to switch it on; the cell types
decide. `heatmap(discrete=TRUE)` is the opt-in for a matrix of numeric **codes**
(a 0/1/2 call matrix), which is otherwise indistinguishable from measurements,
and `discrete=FALSE` pins the continuous reading. Levels sort as R's factors do:
lexically for text, numerically for codes. A matrix that is *part* text and part
numeric is ambiguous and errors, naming a column of each kind.

`scale_fill_manual(values=c("MUT"="#b2182b", "WT"="grey90"))` colours the levels
by name, and levels it does not name keep their default hue — so a two-category
highlight need not enumerate the rest. A positional
`values=c("red","blue",...)` is read level by level and must be at least as long
as the level count (a short list errors with both counts); `scale_fill_brewer(palette=)`
works the same way. `scale_fill_manual(labels=c("0"="WT", "1"="MUT"))` renames
the levels in the key only (the same table `matrix(discrete=TRUE)` reads in
track mode); a label for a level the data lacks errors, and `labels=` over a
numeric matrix errors, since a colourbar has no levels. A *continuous* `scale_fill_*()` over a categorical matrix
errors, as does a manual palette over a numeric one. The cap is 64 levels.

Two things a discrete fill does **not** do. `cluster=rows|cols|both|symmetric`
errors: ward.D2 is Euclidean and there is no distance between two categories, so
the alternatives are `cluster=none`, `cluster=diagonal` (which matches column
names to row names and computes no distance), or ordering the file yourself.
And every heatmap in one figure shares a single fill scale, so a categorical one
and a numeric one cannot be stacked — several categorical heatmaps can, and
share one key, a colour meaning the same in all of them. `labels=on` prints the
category rather than a number. Remember the leading-text-column rule: the first
column is read as row names, so a text matrix meant to be all data loses its
first column to them — give it a name column.

Grammar mode's `geom_tile()` remains the alternative when the layout wants
facets or continuous axes rather than clustering and anchor-placed objects.

### 3. Newick tree — a hierarchy you already have

```sh
cinderplot 'data/celltype68.tre + geom_tree() + geom_tiplab() + geom_nodelab()' tree.pdf
```

Input is **Newick**, not a table: `((a,b)AB,(c,d)CD)root;`. `[...]` comments
(including `[&&NHX:...]`) are skipped, and a quoted name may hold the reserved
characters — `'Neuron, inhibitory'`, `'b''s cell'` for a literal quote. Branch
lengths are **all-or-nothing**: give every branch one and x is cumulative
length, or give none and x is depth (a cladogram). A mix is an error rather than
a guess, and a length on the root is ignored. `geom_tiplab()` draws the
leaf names, `geom_nodelab()` the internal ones — each sits on the branch running
into its node, and on a **cladogram** the branches widen so the labels do not
overprint (x is arbitrary there, so nothing is misrepresented). A phylogram's
lengths are the datum and are never stretched, so its labels can crowd.

`geom_tree(layout=)` takes `rectangular`
(default), `slanted` (straight parent-to-child lines, no spine) or `circular`
(a fan; the canvas becomes square and tip labels radiate, flipped on the left
half so none reads upside down). Omitting `--size` fits one readable row per
tip, or a ring that holds them all when circular.

**Join a table on node/tip name**, ggtree's `%<+%` idiom — the first text column
is the key, `colour=` names the mapped column, and a discrete column gets a key
while a numeric one gets a colourbar:

```sh
# template: levels.tsv = node, level; acc.tsv = tip, accuracy (node/tip names)
cinderplot 'data/celltype68.tre + geom_tree() + geom_tiplab()
  + geom_nodepoint(data="levels.tsv", colour=level)' out.pdf      # internal nodes
cinderplot 'data/celltype68.tre + geom_tree()
  + geom_tiplab(data="acc.tsv", colour=accuracy)' out.pdf         # colour the labels
```

`geom_tippoint()` does the same at the tips. Input is **long form**: several
rows for one name draw several marks stacked back along its branch, so a node
belonging to three categories shows three dots. Names with no row get no mark.
With no `data=`, either point geom draws one plain black mark per tip or node.

**Clades** -- ggtree's verbs, keyed the same way (first column: node id or
name). `geom_hilight(data="clades.tsv", fill=lineage[, alpha=0.5])` shades
each row's clade under the branches: a sector of a circular tree (or a band
of a rectangular one) from half way up the clade's incoming branch to
`extend=` mm (default 1) past the clade's OWN deepest tip, as ggtree draws
it, so a clade of short branches gets a short sector and its
`geom_cladelab()` box sits just outside it. `scale_fill_manual(values=)` names the sector and
box colours and `scale_colour_manual(values=)` the tip/node points, as in
ggplot2; give one alone and it colours both, so a lineage keeps one colour
(`Unassigned="#BDBDBD"` greys those tips). Without either, a clade shares
the hue its level has in a `geom_tippoint()`/`geom_nodepoint()` join, so a
lineage's sector and its tips match.
`geom_cladelab(data=, label=col[, sublabel=col][, fill=col][, size=pt])` puts a filled
box at the clade's outer edge with the label and an optional smaller second
line ("Carcinomas" / "(e.g. colon cancers)"); boxes that would overlap are
pushed outward. `size=8` sets the box title in pt whatever `--font-size` is (the
second line is 0.8 of it). Under a fixed `--size` a circular tree's boxes go
into the free space round the ring, each as near its clade's direction as it
fits, so they can sit to one side of it. `geom_tree(linewidth=0.2)` (ggtree's `size=`, ggplot units,
default 0.5) thins the branches of a dense tree; `geom_tree(colour=NA)`
hides them so the sectors
carry the picture, and `geom_tippoint(size=)` sizes the tip marks (ggplot
mm). A circular tree without tip labels sizes its ring for points, not
labels, and with no `--size` a circular tree's canvas is cropped to what is
drawn (branches, sectors, points, clade boxes, labels), so a lopsided tree
gets no blank margins; an explicit `--size` is kept exactly, and the ring
then takes whatever room the tip labels and clade boxes leave (ggtree), so
`--font-size 12.5 --size 7.5x6` draws the text at its final size and the tree
as large as the slot allows. Without `--size` the canvas grows with
`--font-size`, because the ring is sized from the text. The key is titled by
`labs(colour=)` (point and label keys) or `labs(fill=)` (clade shading); either
names the tree's one key when the other is unset.

```sh
# template: clades.tsv = node (id or name), lineage, sub
cinderplot 'tree.nwk + geom_tree(layout=circular, colour=NA)
  + geom_hilight(data="clades.tsv", fill=lineage)
  + geom_cladelab(data="clades.tsv", label=lineage, sublabel=sub, fill=lineage)
  + geom_tippoint(data="tips.tsv", colour=lineage, size=0.8)' -o tree.svg
```

The key column's **type decides how it joins**, as ggtree's first column does:

- **text** → joins by node/tip *name*. The name must identify exactly one node;
  if it occurs on more than one the join errors rather than matching all of
  them, because every node called `A` matching every `A` row produces a figure
  that reads as correct and is not. A repeated name the table never mentions is
  fine.
- **numeric** → joins by node *id*, which is unique by construction and is the
  only way to address a tree whose names repeat (a taxonomy that carries the
  same name down a single-child chain).

Ids follow ape's `phylo` convention: tips are `1..Ntip` in the order they appear
reading the Newick left to right, then internal nodes from `Ntip+1` with the
root first and the rest in preorder. See them with
`geom_nodelab(label=id)` / `geom_tiplab(label=id)`, which is also how you check
them against `ape` before generating a table in R.


### 4. Genome locus browser — stacked tracks over one or more windows

```sh
cinderplot 'region("chr20:44616522-44655233")
  + cytoband("hg38/cytoband.tsv.gz", height=0.5) + genes("hg38/genes.bed.gz", height=1.5)
  + matrix("data/region_betas_long.tsv", name="b", cluster=samples, rownames=off,
           colnames=off, height=10)' locus.pdf
```

Track verbs: `coverage() interval() genes() arcs() matrix() signal() cytoband()`.
Each takes a file plus the three every track shares: `name= height= data=`. The
rest are per-verb, and an option the verb does not take is refused (the error
lists the ones it does): `coverage()` adds `color= max=`, `interval()`
`color= labels=`, `genes()` `color= transcripts=`, `arcs()` `color=`,
`cytoband()` nothing further, `matrix()` `cluster= rownames= colnames= x= bar=
background= rowgroup= rowmeta= rowcolour= rowbar= discrete= raster=`, and `signal()`
`rowgroup= rowmeta= rowcolour= rowbar= style= bar= smooth= points= colour=c(...)
ylim=c(lo, hi) linewidth= gap= raster=`. Inputs are BED/bedGraph/BEDPE/BED12/matrix TSV, plain or gzipped, and
tabix-indexed when a `.tbi` sits beside the file.

`coverage()` fills a bedGraph (`chrom start end value`) as a depth profile.
`max=N` fixes the top of the lane; left out, the top is the largest value in
the window. Negative values are kept, and the lane then spans the data's own
minimum to maximum with the bars hanging off a zero line — so a log-ratio file
reads as a log-ratio instead of an empty lane. `color=` sets the fill.

`arcs()` curves a link between the two ends of each BEDPE row, which needs at
least six columns (`chrom1 start1 end1 chrom2 start2 end2`); `color=` sets the
stroke. Neither verb clusters or labels rows, so none of `matrix()`/`signal()`'s
row options apply to either.

**`matrix(x=genomic)` puts each cell at its own coordinate** instead of in
probe-index space. The default (`x=index`) gives every probe an equal-width
column and draws a leader fan to its true position — right when the columns
are the point, wrong when the *locus* is: 550 CpGs in a 20 kb window become a
uniform grid that no longer lines up with the gene models above it. Genomic
space draws only the cells that exist, so a dense CpG cluster reads dense and
a gap reads as a gap; there is no fan and no per-probe label band, because
there are no columns to lead to or label. A CpG is 2 bp in a window tens of kb
wide, far under a pixel, so a cell is widened to stay visible — `bar=N` sets
the width in bp explicitly. `background=` colours the stretches with no probe
(default the missing-value grey); an NA cell draws nothing, so the background
shows through. Above 2,000 cells (the heatmap's raster threshold) the cells
are painted into one embedded image per panel, ~300 dpi across the window,
while text and axes stay vector: 42 samples × 2,911 CpGs went from a 26 MB
SVG to 0.4 MB. `raster=FALSE` keeps every cell a vector rect; `raster=TRUE`
rasterizes a small matrix too. The same switch covers the `x=index` leader
fan: `raster=TRUE`, or more than 2,000 columns, draws the fan curves as one
image (a 4,269-curve fan took a DMR panel from 2.28 MB to 0.86 MB).
`signal(raster=)` does the same for a signal track's bars, points and lines
(auto above 2,000 data rows): every strip and its baseline go into ONE
image per track and window, cropped to the marks and drawn without
antialiasing (crisp bars compress to a fraction), while the frame, axis and
row labels stay vector. A `style="bars"` panel of 28k bars went from 6.0 MB
to 0.13 MB; 27 libraries x 11 windows from 1.39 MB to 0.49 MB.

**`matrix(discrete=TRUE)` reads the cell values as category codes** — a 0/1
call matrix is indistinguishable from betas without being told — and is
`heatmap(discrete=TRUE)`'s twin: each distinct value becomes a level (sorted
numerically, keyed by value), coloured by `scale_fill_manual(values=c("0"="#4575b4",
"1"="#d73027"))` by level name (unnamed levels keep their hue) or the hue wheel,
and the cells paint the level's colour. A continuous `scale_fill_*()` over
`discrete=TRUE` errors, as does a manual palette over a numeric matrix, both
naming the other reading. **`legend()` is the track browser's one heatmap-mode
verb**: it takes no placement (it sits in the right margin, vertically centred
on the matrix band, and `right_of()` etc. error saying so), needs a `matrix()`
track (one — two matrices error), and draws the key for a discrete matrix or
the 0..1 colourbar for a continuous one. `title=` names it (default
`labs(fill=)`). `scale_fill_manual(labels=c("0"="Unmethylated", "1"="Methylated"))`
renames the levels in the key only — colours are still keyed by the level as
the file writes it, and a label for a level the data lacks errors naming it. A
discrete key ends with a swatch in the background colour whenever the matrix
has `background=` or NA cells, labelled by `legend(missing="Missing")` (default
`NA`; `missing=none` drops it):

```sh
# template: windows.bed = chrom, start, end[, name];
#           calls_long.tsv = chrom, beg, end, value (0/1), sample ("group | label")
cinderplot 'regions("windows.bed") + genes("hg38/genes.bed.gz", height=0.8)
  + matrix("calls_long.tsv", name="m", x=genomic, bar=8, background="#bdbdbd",
           rowgroup=" | ", cluster=none, discrete=TRUE, height=3.2)
  + scale_fill_manual(values=c("0"="#4575b4", "1"="#d73027"),
                      labels=c("0"="Unmethylated", "1"="Methylated"))
  + legend(missing="Missing", title="Call")' calls.pdf
```

**`rowgroup="SEP"` splits each sample name** on the separator: the part before
it is a group, the part after is that row's label. Sixty rows of
`Bladder-Epithelial | truth` are a stack of repeated prefixes; grouped, the
cell type is written once beside its run, each row keeps only what
distinguishes it, and a rule separates one run from the next. Runs are
*consecutive* rows, so the display order decides them — a scattered group
shows as several runs rather than being silently merged. A name without the
separator keeps its whole label and forms no group.

```sh
# template: betas_long.tsv = chrom, beg, end, beta, sample ("group | label")
cinderplot 'region("chr1:202004435-202019137") + genes("hg38/genes.bed.gz", height=0.6)
  + matrix("betas_long.tsv", x=genomic, rowgroup=" | ", cluster=none, height=5)' locus.pdf
```

**`rowcolour="colours.tsv"` colours the annotations** (also `rowcolor=`), in one
of two shapes chosen by the header:

- with `rowgroup=`, a two-column `group colour` (or `color`) table, one line per
  group: the group name is written in that colour with a filled swatch beside
  it (band-only when `rowbar=on`, see below), so a lineage reads at a glance.
- with `rowmeta=`, a three-column `column value colour` table mapping a value in
  any annotation column to a colour, so a `cell_type` band and a `source` band
  draw from one file.

A group/value the table does not name gets the hue palette (per column, over
that column's distinct values in first-appearance order); a colour that does not
parse is an error naming the row. `rowcolour=` needs `rowgroup=` or `rowmeta=` —
without either there is nothing to colour.

**`rowmeta="samples.tsv"` reads annotations from a sample metadata sheet**
(`matrix()` and `signal()`). Its first column is the sample key (matching the
`sample` column of the long input); every other column is an annotation
(`cell_type`, `source`, …). Every sample the track draws must be in the sheet,
or it errors naming the first missing one. The sheet is drawn only through
`rowbar="col,…"` — `rowmeta=` on its own, or with the bare `rowbar=on`, is
refused and says so. `rowmeta=` and `rowgroup=` are
mutually exclusive — one splits an annotation out of the name, the other reads a
sheet.

**`rowbar=` draws annotation bands** against the left edge of the panel — the
band's *extent*, the way heatmap mode's `annotation(left_of())` reads — in two
forms:

- **`rowbar=on`** (default off) with `rowgroup=` + `rowcolour=`: the single band
  that follows the split group. This is now *band-only* — it replaces the swatch
  rather than adding to it (plain `rowcolour=` without `rowbar=` still draws the
  swatch beside the name).
- **`rowbar="cell_type,source"`** with `rowmeta=`: a comma-separated, ordered
  list of metadata columns, each drawn as its own adjacent band (leftmost band =
  first name in the list). Each band spans the consecutive run of rows sharing
  that column's value; the **first** column also gives the group label written
  once per run and the run-separator rules (so a `source` band alternates
  truth/reconstruction within a `cell_type` run). A column not in the sheet
  errors naming it and listing the sheet's columns.

```sh
# template: betas_long.tsv = chrom, beg, end, beta, sample ("group | label")
# single band, band-only (rowgroup path)
printf 'group\tcolour\nNeuron\t#d62728\nHepatocyte\tsteelblue\n' > colours.tsv
cinderplot 'region("chr1:202004435-202019137")
  + matrix("betas_long.tsv", x=genomic, rowgroup=" | ", rowcolour="colours.tsv",
           rowbar=on, cluster=none, height=5)' locus.pdf

# two bands from a metadata sheet
printf 'sample\tcell_type\tsource\nBreast|truth\tBreast\tGround truth\n...' > samples.tsv
printf 'column\tvalue\tcolour\ncell_type\tBreast\t#a6b727\nsource\tGround truth\t#000000\nsource\tReconstruction\t#e69f00\n' > rowcolours.tsv
cinderplot 'region("chr1:202004435-202019137")
  + matrix("calls_long.tsv", x=genomic, discrete=TRUE, rowmeta="samples.tsv",
           rowbar="cell_type,source", rowcolour="rowcolours.tsv", cluster=none, height=5)' locus.pdf
```

**Track mode renders every label at one size** — row/strip labels, the track
`name=`, the `regions()` panel titles, the kb-axis numbers and the legend title
all share one size, 9/11 of the base (9 pt at the default 11), and
`--font-size` / `theme_*(base_size=)` scale that one size. A locus figure does not rank a panel
title above a row label the way a grammar figure ranks its axis title above axis
text; the browser's labels are peers. (Grammar, heatmap and tree modes keep
their hierarchy.) The one exception is **shrink-to-fit**: a feature label that
would not fit at the flat size — a `genes()` or `interval()` name that would run
past its lane or the panel edge, a `matrix()`/`signal()` row label taller than
its row — is shrunk toward a ~5.5pt floor until it fits. A feature name is
dropped if it will not fit even at the floor; a row label is never dropped, it
stops at the floor (never above the size asked for). Lane packing reserves the
full-size width, so a shrunk name leaves a gap rather than overlapping its
neighbour. A `signal()` panel is framed like a `matrix()` one.

**`interval()` names each feature from its 4th BED column**, to the right of
the box — but only where the name fits before the next feature in its lane.
A CpG tick track of 380 named 2-bp features would otherwise print 380 names
over one another; by default a crowded name is shrunk toward the ~5.5pt floor to
fit the gap and only dropped if it still will not (the way `genes()` keeps names
from colliding), and the boxes stay. `labels=on` draws every name regardless
(still shrunk to the panel edge), `labels=off` draws none; a 3-column BED has no
names to draw.

**`signal()` draws continuous traces under the same axis** — the manuscript's
bottom panel: per cell type one strip, the ground truth as a black line over N
reconstructions in orange, points behind, loess-smoothed, on the genomic x of
the `matrix()` above it. It reads the long shape `matrix()` reads,
`chrom beg end value sample [series]` (`beta` heads the value column just as
well): one strip per `sample`, stacked top to bottom in file order like matrix
rows, and within a strip one line per `series` through that series' rows in
position order (no `series` column: one line per strip). `smooth=SPAN` draws
each series as its loess with that span, the fit `geom_smooth(span=)` draws;
`smooth=0` (the default) is the raw polyline. `points=on` puts the raw points
behind the lines, small and translucent. `ylim=c(lo, hi)` pins every strip to
one value range (betas want `c(0, 1)`); otherwise each strip spans its own
min..max, and a value outside `ylim=` is clipped to its strip, never rescaled.
`colour=c("Ground Truth"="#000000", "Reconstruction 1"="#e69f00", ...)` names a
colour per series, the list `scale_colour_manual(values=)` takes; series it
does not name keep a hue, a name it gives that is not in the data is an error,
and a positional list must cover every series. A single `colour="grey40"`
paints every series alike. The first series — in `colour=c(...)` when it names
them, else in the file — is drawn on top, so a reference trace listed first
does not vanish under the rest. `rowgroup=`/`rowcolour=`/`rowbar=` and the
`rowmeta=` metadata bands work exactly as on `matrix()` (the group once beside
its run, a rule between runs, the coloured name and swatch or the annotation
bands); a `name=` stands rotated at the gutter's left edge, since the strips own
the label column. `height=` is a row weight like the matrix's, and
the strips share it equally; `linewidth=` (or `size=`) is in ggplot units,
default 0.5. Under `regions()` each window draws the rows inside it, and the
strip order and ranges come from the whole file so a strip means the same row
in every window. A faint baseline marks each strip's low end. `gap=PT` is the fixed blank between strips (default 2 pt), so adjacent lanes read as two lanes rather than one trace crossing a baseline; `gap=0` removes it.

**`signal(style="bars")` is the focal-methylation view** — one vertical bar
per row at its own coordinate, rising from the strip's low end to its value
(a bar per CpG, height = beta), one strip per sample, under a `genes()` lane
and inside `regions()`. It reads the same long table. A bar takes its series'
colour, so a focal CpG is its own `series` (`focal` vs `other`) coloured with
`colour=c(focal="#E8341C", other="#2F6FE4")`. A CpG is far under a pixel, so
a bar is widened to a hairline; `bar=N` sets the width in bp. `ylim=c(0, 1)`
pins the bar scale; a value outside it is clipped to the strip. `smooth=` and
`points=` belong to the default `style="line"` and are refused with bars.

```sh
# template: betas_long.tsv = chrom, beg, end, value, sample, series (focal/other)
cinderplot 'region("chr11:118885846-118886346") + genes("hg38/genes.bed.gz", height=1)
  + signal("betas_long.tsv", style="bars", rowgroup=" | ", ylim=c(0, 1), height=8,
           colour=c(focal="#E8341C", other="#2F6FE4"))' focal.svg
```

```sh
# template: windows.bed = chrom, start, end[, name]; calls_long.tsv = chrom, beg,
#   end, value, sample; betas_long.tsv = chrom, beg, end, beta, sample, series
cinderplot 'regions("windows.bed") + genes("hg38/genes.bed.gz", height=0.8)
  + matrix("calls_long.tsv", x=genomic, rowgroup=" | ", cluster=none, colnames=off, height=3)
  + signal("betas_long.tsv", height=2.5, smooth=0.25, points=on, ylim=c(0, 1),
           colour=c("Ground Truth"="#000000", "Reconstruction 1"="#e69f00"))' fig.pdf
```

`.gz` allowed. `region()` with no argument infers the window from `matrix()`,
and `-r chr:start-end` / `--region` on the command line supplies it from
outside the expression (a shell loop over loci). Region strings are 0-based,
half-open like BED (`chr1:100-200` covers BED bases 100..199).

**Several windows on one axis** — `regions("windows.bed")` lays each window in
its own panel with a real gap between them, sharing the sample rows, colour
scale and legend:

```sh
cinderplot 'regions("data/ada_windows.bed") + genes("hg38/genes.bed.gz", height=1.4)
  + matrix("data/region_betas_long.tsv", name="b", cluster=samples, colnames=off,
           height=9)' multi.pdf
```

`windows.bed` is `chrom start end [name]`; the optional name titles the panel.
A header row is tolerated. Panel widths follow the matrix column count when a
matrix track is present, so a cell is about the same width in every window.
Supported inside `regions()` so far: `matrix()`, `genes()`, `interval()`,
`signal()`.

Too many windows for one row: `regions("windows.bed", ncol=8)` (or `nrow=3`)
wraps them into rows, as `facet_wrap(ncol=)` does. Each row repeats the whole
track stack with its own row names, titles and axes; rows share the height
equally (an auto height grows with the row count). Widths still follow the
column count within a row, and a short last row keeps the full rows' cell
width rather than stretching. `legend()` and the box key sit beside the
first row.

**Marking calls on a `matrix()` track** — `highlight()` again, addressed by
sample row and genomic span rather than row and column:

```sh
# template: betas_long.tsv = chrom, beg, end, beta, sample (sample RCC-KI258T)
cinderplot 'region("chr10:131089928-131099667")
  + matrix("betas_long.tsv", name="beta", cluster=none, height=5)
  + highlight(name="beta", row="RCC-KI258T", region="chr10:131092575-131093386",
              colour="#d73027", label="F")
  + highlight(name="beta", row="RCC-KI258T", region="chr10:131096625-131097007",
              colour="#e08214", linetype="dashed")' out.pdf
```

The box spans the probe *columns* whose position falls in the span (the
heatmap's x is probe-index space, so its edges are column edges), over that
sample's row band. `linetype=` takes solid/dashed/dotted, `label=` writes a
small tag at the top-right corner in the box colour, and `name=` picks the
matrix track when there is more than one.

For many boxes — a classifier's output over a `regions()` grid — give a file
instead: `highlight("boxes.tsv", name="beta")` with columns
`row chrom beg end [colour] [label] [linetype] [linewidth] [key]`, one box per
line and no cap (the inline form is capped at 64 calls). Under `regions()` each
box lands in whichever panel contains its span; a box outside every panel, or
covering no probe column, warns on stderr rather than failing the figure. An
unknown sample row is an error.

- **Key** — a `key` column (or `key="retention"` on an inline call) names each
  box's category, and a key of stroked squares is drawn in the right margin,
  one entry per distinct key in file order, in the first such box's colour,
  linetype and width; `labs(colour="mode")` titles it. This is the
  `geom_rect(aes(colour=category), fill=NA) + scale_colour_manual()` legend.
- **Weight** — a `linewidth` column (ggplot units, default 1; `linewidth=` on
  the call sets the default) thins the boxes the eye should pass over.
- **Separation** — `inset=0.6` pulls every edge in by that many pt, so boxes on
  adjacent rows stay two lines instead of merging; `halo=TRUE` strokes white
  under each box so a blue box reads on blue cells. Both go on the call, file
  form or inline.

### 5. Chord diagram — circlize's chordDiagram() defaults, its own mode

```sh
cinderplot 'data/chord_flows.csv + chord(gap=2, alpha=0.6)
  + scale_fill_manual(values=c(Astro="#1b9e77", Endo="#d95f02", Micro="#7570b3",
                               Neuron="#e7298a", OPC="#66a61e"))' chord.pdf --size 6x6
```

Input is a long (from, to, value) table (`from=`/`to=`/`value=` name other
columns; defaults are those names, else the first three columns). Sectors
are the union of from/to names in first-appearance order, arc length
proportional to each sector's total flow, with an outer colour band and the
name outside. Ribbons connect source and target sub-arcs, width
proportional to value, coloured by SOURCE with `alpha=` translucency, drawn
largest-first so small flows stay visible; self-links work. Values must be
positive; sector colours default to the hue palette, with named
`scale_fill_manual(values=)` overriding per sector. `order=c(...)` gives an
explicit complete sector order (circlize's order=), and `bipartite=TRUE`
puts every from-sector first, then every to-sector, with a 10-degree gap
between the two groups — the readable layout for source-to-target flows;
a name on both sides (a self-link) errors there. Directional arrows and
circlize's scaling options are not implemented.

### 6. Venn diagram — regions that list their items, its own mode

```sh
# template: membership.tsv = item, set, n, colour (one row per membership)
cinderplot 'venn("membership.tsv", item=item, set=set, n=n, colour=colour,
                 sets=c("Array","Sequencing"), set_colours=c("#3465a8","#3a7d3a"),
                 subtitle=c("EPICv2 · {k} cell types · {n} samples", "EM-seq · {k} cell types · {n} samples"),
                 labels=c(Naive_CD8T="Naive CD8 T"))
  + labs(caption="One dot per sample.") + theme_minimal(base_size=12)' venn.svg
```

Input is long: one row per (item, set) membership, with an optional count
`n` and an optional item `colour` (defaults: columns named item, set, n,
colour). Two translucent ellipses with set-coloured outlines and bold
coloured titles; each region lists its items as a column in input order, and
each item carries ONE DOT PER SAMPLE (n) in its colour (else the set's). In
the overlap set A's dots sit left of the label and set B's right, with the
set names as small captions under the runs. Without `n`, one swatch dot per
membership. The ellipses are sized to their contents and the canvas follows
(omit `--size`; a smaller `--size` scales the whole diagram down).
`subtitle=` substitutes `{k}` (items in that set) and `{n}` (its samples);
the default is "{k} items · {n} samples"; `subtitle="none"` (or an empty
string per set, `c("", "")`) drops the line. `captions=FALSE` drops the set
names under the overlap's dot runs. `shape=col` draws each (item, set) row's
dots in its own glyph -- several rows of one item in one set make one run, in
input order -- with a glyph key under the diagram; `scale_shape_manual(values=
c(matched=16, "5modC only"=15, "5hmC only"=17))` picks glyphs by R pch (16
circle, 15 square, 17 triangle, 18 diamond, 25 down-triangle, 3 plus; it maps
`aes(shape=)` in grammar mode too), else ggplot's shape order. Text size follows
`base_size` and the ellipses fit their item columns, so `base_size=` alone
does not make the labels read larger in a fixed-width panel; shrink the dots
instead with `dot_size=` / `dot_step=` (multipliers on the default radius and
spacing, e.g. 0.8 and 0.75), which narrows the diagram at the same font.
Each ellipse is fitted to its own region (one height, two widths), so shorter
labels on one side narrow that side. `ncol=N` wraps each one-set region's list
into N columns and `max_rows=k` wraps any one-set region longer than k items
(the overlap stays one column): a shorter, wider diagram. `guides(shape=
"none")` hides the glyph key. `set_colours=` colours the titles, edges and
fill together; `outline=` and `fill=` (one colour, or `c(...)` per set) set
the edge and interior apart from it, and `fill_alpha=` the fill's opacity
(default 0.07; 0 or `fill="none"` leaves the interior empty): black edges on
a clear interior is `set_colours=c("black","black"), fill="none"`.
`theme(legend.text=element_text(size=13))` enlarges the glyph key's labels.
`labels=c(key="Label")` renames
items, `sets=` fixes the set order, `theme_*(base_size=)` sets the text size,
`labs(title=, caption=)` apply. Three sets work too: three equal circles on
a triangle (the third set's title below), the radius growing until every one
of the seven regions holds its item column; there an item's dots come as one
run per member set in set order, each dot filled in the item colour and
OUTLINED in that set's colour, so a run names its set without a caption.
Four or more sets are refused.

### 7. UpSet plot — intersection bars over a membership matrix, its own mode

```sh
printf 'pattern\tset\tn\tdirection\nA&B\tA\t30\thypo\nA&B\tB\t30\thypo\nA\tA\t12\thyper\nB\tB\t20\thypo\n' > patterns.tsv
cinderplot 'patterns.tsv + upset(intersection=pattern, set=set, n=n, fill=direction)
  + scale_fill_manual(values=c(hypo="#2C7FB8", hyper="#D95F0E"))' -o u.svg --size 6x4
```

UpSetR / ComplexHeatmap's UpSet: one column per intersection, its size as a
bar on top, its member sets as dark dots in a set-by-intersection matrix
below (non-members light grey, every other row shaded), joined by a vertical
line. Input is long: one row per (intersection, member set), with the size
`n` repeated on each of an intersection's rows (two different sizes for one
intersection are an error). Defaults are columns named intersection, set, n.
`fill=` names a column with one level per intersection that colours its bar,
via `scale_fill_manual(values=)` (named or positional) or the hue wheel, with
its own legend. Without it the bars are dark grey. Columns keep the file's
order (`order="input"`, the default: a file already ranked) or sort largest
first (`order="n"`); `max=N` keeps the first N. Rows follow `sets=c(...)`,
else first appearance. `set_size=TRUE` adds UpSetR's set-size bars left of
the set names, summed over every intersection in the file. A `--size`
stretches the columns and gives the bar panel about 40% of the height,
shrinking the rows first. `labs(title=, caption=, y=, fill=)` and
`theme_*(base_size=)` apply.

## When unsure, try it

Every unimplemented verb, aesthetic or option fails with a message that
**enumerates the supported subset**, so a wrong guess costs one fast run and
returns a menu rather than a syntax error.

Known absent: the `geom_smooth()` confidence ribbon (`se=TRUE`),
an arbitrary `theme()` (presets only), dodged bars (stacking exists), and
statistical transformations beyond binning, density and loess.

## Traps

1. **`y` must be numeric except with `geom_tile()`.** A category-vs-value bar
   chart is `aes(x=factor(cat), y=value) + geom_col() + coord_flip()`, not
   `aes(x=value, y=cat)`.
2. **`geom_boxplot()` and `geom_bar()` need a discrete x** — wrap it:
   `aes(x=factor(g), ...)`. A text column is discrete already.
3. **`geom_col()` stacks** (ggplot's default position): duplicated x rows are
   summed, with or without a fill; with a varying discrete fill
   `aes(x=donor, y=pct, fill=class) + geom_col()` stacks the groups with the
   last factor level at the bottom.
   Stacking needs a discrete x and refuses negative values. A *continuous*
   `fill=` maps each bar through the gradient scale instead (a colourbar
   legend, as `geom_rect()` has). `geom_histogram()` still requires its fill
   constant per panel; `geom_bar()` refuses a continuous fill (it counts rows
   itself); dodging is not implemented.
4. **`geom_histogram()`/`geom_bar()`/`geom_density()` compute y themselves** (`geom_density_ridges()` maps a discrete y) —
   do not map `y`, and do not combine them with other data geoms.
5. **Factor level order is sorted, R-style.** Impose an order with `levels=`:
   `facet_wrap(~panel, levels=c("b","a"))` or `aes(colour=factor(m, levels=c("B","A")))`,
   or order an axis by the data with `aes(reorder(label, value, FUN=median), value)`.
   Unlike R, `levels=` must name **every** value present — an unlisted value is
   an error, not a silent drop to NA that would delete rows from the figure.
6. **A long default axis or legend title can squeeze the panel.** The default
   title is the verbatim `aes()` text; set it with `labs()` if it is long.
7. **Caps error instead of lying.** `scale_*_manual(values=)` holds 64
   colours; more errors, and a positional list shorter than the factor (or the
   heatmap's category count) errors naming both counts. A discrete heatmap fill
   caps at 64 levels for the same reason. There is no discrete-category or legend-level cap any
   more. Still hard limits: 8 layers, 12 tracks, 32 heatmap objects, 256
   breaks/labels. A legend stack taller than the figure grows the auto-fit
   canvas in grammar mode, and wraps into further columns in heatmap mode;
   under an explicit `--size` a legend that still cannot fit warns before
   clipping.
8. **`coord_flip()` is grammar-mode only** — it errors with `scale_x_genome()`
   and `ideogram()`, and is ignored in heatmap and track modes.
9. **A dense scatter is the one slow case — use `geom_point(raster=TRUE)`.**
   A vector PDF spends ~136 bytes and one fill per point, so 10^6 points takes
   ~18 s and a 31 MB file. `raster=TRUE` draws that layer into an embedded
   300-dpi image (as R's ggrastr does), leaving axes, ticks and legend as vector
   text: ~9 s and 0.35 MB. Aggregating geoms do not need it.
10. **The default font is Arial.** If it is missing, Cairo substitutes and the
    figure will not match the gallery.
11. **A categorical heatmap cannot be clustered.** Text cells (or
    `heatmap(discrete=TRUE)`) switch the fill to a discrete key, and `cluster=`
    then errors: there is no Euclidean distance between two categories. Use
    `cluster=diagonal`, `cluster=none`, or order the rows in the file. The
    first column is still read as row names, so an all-text matrix meant to be
    all data loses its first column.
