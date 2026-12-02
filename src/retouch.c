/* retouch.c - retouch window: drawing tools, clone stamp, healing and local adjustment brushes.
 * The working image is a cairo image surface: vector tools draw on it with cairo,
 * brushes modify its pixels directly. Undo stores the before/after of each stroke's bounding box. */
#include "common.h"
#include <math.h>
#include <string.h>

typedef enum {
    T_PEN, T_HIGHLIGHT, T_LINE, T_ARROW, T_RECT, T_ELLIPSE, T_TEXT,
    T_CLONE, T_HEAL, T_BLUR, T_SHARPEN, T_GRAIN, T_LIGHTEN, T_DARKEN, T_SATURATE, T_DESATURATE,
    N_TOOLS
} Tool;

static const struct { const char *name, *hint; int size, hardness, strength; } tools[N_TOOLS] = {
    {"Pen", "Freehand drawing with the chosen color.", 6, 100, 100},
    {"Highlighter", "Translucent marker that darkens like a real highlighter.", 24, 100, 50},
    {"Line", "Drag to draw a straight line.", 4, 100, 100},
    {"Arrow", "Drag from the tail to the tip of the arrow.", 4, 100, 100},
    {"Rectangle", "Drag to draw a rectangle (tick Fill for a solid one).", 4, 100, 100},
    {"Ellipse", "Drag to draw an ellipse (tick Fill for a solid one).", 4, 100, 100},
    {"Text", "Click where the text should start.", 48, 100, 100},
    {"Clone Stamp", "Ctrl+click to pick the source, then paint to copy it.", 40, 60, 100},
    {"Healing Brush", "Paint over a blemish and release. Ctrl+click picks a source; "
                      "without one the best nearby texture is found automatically.", 30, 100, 100},
    {"Blur", "Paint to soften details.", 40, 50, 50},
    {"Sharpen", "Paint to sharpen details (luminance only, so colors stay clean). Strength 100 = 300%; "
                "going over the same spot within one stroke does not add up.", 60, 50, 70},
    {"Film Grain", "Paint to add film grain, strongest in the midtones. Strength sets the amount, "
                   "Grain size and Roughness its look.", 120, 50, 30},
    {"Lighten (dodge)", "Paint to brighten areas.", 60, 30, 30},
    {"Darken (burn)", "Paint to darken areas.", 60, 30, 30},
    {"Saturate", "Paint to make colors more vivid.", 60, 30, 40},
    {"Desaturate", "Paint to remove color.", 60, 30, 40},
};

typedef struct { int x, y, w, h; guint32 *before, *after; } Patch;

typedef struct {
    GtkWidget *win, *area, *status, *size, *hard, *strength, *color, *fill, *font, *hint;
    GtkWidget *eff_radius, *grain_size, *rough, *mono, *whole;
    GtkWidget *btn[N_TOOLS];
    cairo_surface_t *surf, *orig, *snap;
    int iw, ih;
    gboolean alpha;
    Tool tool;
    gboolean fit;
    double zoom, cx, cy;
    gboolean painting, panning, space;
    double px, py, pcx, pcy;
    double lx, ly, sx, sy, ex, ey;     /* last dab, shape start, shape end (image coords) */
    GArray *pts;                       /* pen path or heal dabs (image coords) */
    int bx0, by0, bx1, by1;            /* bounding box touched by the current stroke */
    gboolean src_set, off_valid;
    double srcx, srcy, offx, offy;
    double mx, my;
    gboolean mouse_in;
    /* effect brushes (sharpen, grain): the effect is computed once per stroke from
     * the snapshot, in tiles as the brush reaches them; the brush only sets how much of it shows */
    cairo_surface_t *eff;
    guint8 *tile_ok, *cov;
    int ntx, nty;
    double e_radius, e_amount, e_size, e_rough;
    gboolean e_mono;
    GSList *undo, *redo;
    gboolean modified;
    RetouchDone done;
    gpointer data;
} Retouch;

/* ---------- pixel helpers ---------- */

static inline guint32 *pix(cairo_surface_t *s, int x, int y)
{
    return (guint32 *)(cairo_image_surface_get_data(s) + (gsize)y * cairo_image_surface_get_stride(s)) + x;
}

static inline void unpack(guint32 p, double *c)
{
    c[0] = (p >> 16) & 255;
    c[1] = (p >> 8) & 255;
    c[2] = p & 255;
    c[3] = p >> 24;
}

static inline guint32 pack(Retouch *r, const double *c)
{
    double a = r->alpha ? CLAMP(c[3], 0, 255) : 255;
    guint32 v[3];
    for (int i = 0; i < 3; i++)
        v[i] = (guint32)CLAMP(c[i] + 0.5, 0, a);   /* premultiplied: color never exceeds alpha */
    return (guint32)(a + 0.5) << 24 | v[0] << 16 | v[1] << 8 | v[2];
}

static cairo_surface_t *dup_surface(cairo_surface_t *s)
{
    cairo_surface_flush(s);
    cairo_surface_t *d = cairo_image_surface_create(cairo_image_surface_get_format(s),
                                                    cairo_image_surface_get_width(s),
                                                    cairo_image_surface_get_height(s));
    cairo_surface_flush(d);
    memcpy(cairo_image_surface_get_data(d), cairo_image_surface_get_data(s),
           (gsize)cairo_image_surface_get_stride(s) * cairo_image_surface_get_height(s));
    cairo_surface_mark_dirty(d);
    return d;
}

static void copy_rect(cairo_surface_t *dst, cairo_surface_t *src, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
        return;
    cairo_surface_flush(dst);
    for (int j = 0; j < h; j++)
        memcpy(pix(dst, x, y + j), pix(src, x, y + j), (gsize)w * 4);
    cairo_surface_mark_dirty_rectangle(dst, x, y, w, h);
}

static void grow_box(Retouch *r, double x0, double y0, double x1, double y1)
{
    r->bx0 = MIN(r->bx0, (int)floor(MAX(0, x0)));
    r->by0 = MIN(r->by0, (int)floor(MAX(0, y0)));
    r->bx1 = MAX(r->bx1, (int)ceil(MIN(r->iw, x1)));
    r->by1 = MAX(r->by1, (int)ceil(MIN(r->ih, y1)));
}

/* ---------- options ---------- */

static double opt_size(Retouch *r) { return gtk_range_get_value(GTK_RANGE(r->size)); }
static double opt_hard(Retouch *r) { return gtk_range_get_value(GTK_RANGE(r->hard)) / 100.0; }
static double opt_strength(Retouch *r) { return gtk_range_get_value(GTK_RANGE(r->strength)) / 100.0; }

static void opt_color(Retouch *r, GdkRGBA *c)
{
    gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(r->color), c);
}

static gboolean is_vector(Tool t) { return t <= T_TEXT; }
static gboolean is_effect(Tool t) { return t == T_SHARPEN || t == T_GRAIN; }

/* ---------- view geometry ---------- */

static double view_scale(Retouch *r)
{
    if (!r->fit)
        return r->zoom;
    int aw = gtk_widget_get_allocated_width(r->area), ah = gtk_widget_get_allocated_height(r->area);
    double s = MIN((double)aw / r->iw, (double)ah / r->ih);
    return s > 0 ? MIN(s, 1.0) : 1.0;
}

static void origin(Retouch *r, double *ox, double *oy)
{
    double s = view_scale(r);
    int aw = gtk_widget_get_allocated_width(r->area), ah = gtk_widget_get_allocated_height(r->area);
    r->cx = r->iw * s <= aw ? r->iw / 2.0 : CLAMP(r->cx, aw / (2 * s), r->iw - aw / (2 * s));
    r->cy = r->ih * s <= ah ? r->ih / 2.0 : CLAMP(r->cy, ah / (2 * s), r->ih - ah / (2 * s));
    *ox = floor(aw / 2.0 - r->cx * s);
    *oy = floor(ah / 2.0 - r->cy * s);
}

static void to_image(Retouch *r, double x, double y, double *ix, double *iy)
{
    double ox, oy, s = view_scale(r);
    origin(r, &ox, &oy);
    *ix = (x - ox) / s;
    *iy = (y - oy) / s;
}

static void update_status(Retouch *r)
{
    char *t = g_strdup_printf("%s   |   Zoom %.0f%%   |   %d × %d   |   Size %.0f px%s%s", tools[r->tool].name,
                              view_scale(r) * 100, r->iw, r->ih, opt_size(r),
                              r->src_set ? "   |   source set" : "",
                              r->undo ? "   |   Ctrl+Z to undo" : "");
    gtk_label_set_text(GTK_LABEL(r->status), t);
    g_free(t);
    gtk_widget_queue_draw(r->area);
}

static void zoom_at(Retouch *r, double factor, double mx, double my)
{
    int aw = gtk_widget_get_allocated_width(r->area), ah = gtk_widget_get_allocated_height(r->area);
    double ix, iy;
    to_image(r, mx, my, &ix, &iy);
    double ns = CLAMP(view_scale(r) * factor, 0.02, 32.0);
    r->fit = FALSE;
    r->zoom = ns;
    r->cx = ix - (mx - aw / 2.0) / ns;
    r->cy = iy - (my - ah / 2.0) / ns;
    update_status(r);
}

#define EFF_TILE 256

/* ---------- undo ---------- */

static guint32 *grab(cairo_surface_t *s, int x, int y, int w, int h)
{
    guint32 *buf = g_new(guint32, (gsize)w * h);
    cairo_surface_flush(s);
    for (int j = 0; j < h; j++)
        memcpy(buf + (gsize)j * w, pix(s, x, y + j), (gsize)w * 4);
    return buf;
}

static void put(cairo_surface_t *s, const guint32 *buf, int x, int y, int w, int h)
{
    cairo_surface_flush(s);
    for (int j = 0; j < h; j++)
        memcpy(pix(s, x, y + j), buf + (gsize)j * w, (gsize)w * 4);
    cairo_surface_mark_dirty_rectangle(s, x, y, w, h);
}

static void patch_free(gpointer p)
{
    Patch *pt = p;
    g_free(pt->before);
    g_free(pt->after);
    g_free(pt);
}

static void stroke_begin(Retouch *r)
{
    if (r->snap)
        cairo_surface_destroy(r->snap);
    r->snap = dup_surface(r->surf);
    r->bx0 = r->iw;
    r->by0 = r->ih;
    r->bx1 = r->by1 = 0;
    if (is_effect(r->tool)) {   /* the settings of this stroke */
        double st = opt_strength(r);   /* 0..1 */
        r->e_radius = gtk_range_get_value(GTK_RANGE(r->eff_radius));
        /* sharpen: amount in % (up to 300); grain: levels */
        r->e_amount = r->tool == T_SHARPEN ? st * 300 : st * 40;
        r->e_size = gtk_range_get_value(GTK_RANGE(r->grain_size));
        r->e_rough = gtk_range_get_value(GTK_RANGE(r->rough)) / 100.0;
        r->e_mono = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(r->mono));
        r->ntx = (r->iw + EFF_TILE - 1) / EFF_TILE;
        r->nty = (r->ih + EFF_TILE - 1) / EFF_TILE;
        r->tile_ok = g_malloc0((gsize)r->ntx * r->nty);
        r->cov = g_malloc0((gsize)r->iw * r->ih);
        r->eff = cairo_image_surface_create(cairo_image_surface_get_format(r->surf), r->iw, r->ih);
    }
}

static void effect_free(Retouch *r)
{
    g_clear_pointer(&r->tile_ok, g_free);
    g_clear_pointer(&r->cov, g_free);
    g_clear_pointer(&r->eff, cairo_surface_destroy);
}

/* Records the stroke's bounding box (from the snapshot and the result) as one undo step. */
static void stroke_end(Retouch *r)
{
    int w = r->bx1 - r->bx0, h = r->by1 - r->by0;
    if (w > 0 && h > 0) {
        Patch *p = g_new(Patch, 1);
        p->x = r->bx0, p->y = r->by0, p->w = w, p->h = h;
        p->before = grab(r->snap, p->x, p->y, w, h);
        p->after = grab(r->surf, p->x, p->y, w, h);
        r->undo = g_slist_prepend(r->undo, p);
        g_slist_free_full(r->redo, patch_free);
        r->redo = NULL;
        r->modified = TRUE;
    }
    effect_free(r);
    update_status(r);
}

static void act_undo(Retouch *r)
{
    if (!r->undo)
        return;
    Patch *p = r->undo->data;
    put(r->surf, p->before, p->x, p->y, p->w, p->h);
    r->undo = g_slist_delete_link(r->undo, r->undo);
    r->redo = g_slist_prepend(r->redo, p);
    update_status(r);
}

static void act_redo(Retouch *r)
{
    if (!r->redo)
        return;
    Patch *p = r->redo->data;
    put(r->surf, p->after, p->x, p->y, p->w, p->h);
    r->redo = g_slist_delete_link(r->redo, r->redo);
    r->undo = g_slist_prepend(r->undo, p);
    update_status(r);
}

/* ---------- vector tools ---------- */

static void set_color(Retouch *r, cairo_t *cr)
{
    GdkRGBA c;
    opt_color(r, &c);
    cairo_set_source_rgba(cr, c.red, c.green, c.blue, c.alpha * opt_strength(r));
}

/* Restores the area touched so far and redraws the whole shape, so a stroke
 * never darkens itself where its own segments overlap. */
static void redraw_vector(Retouch *r)
{
    copy_rect(r->surf, r->snap, r->bx0, r->by0, r->bx1 - r->bx0, r->by1 - r->by0);
    cairo_t *cr = cairo_create(r->surf);
    double lw = opt_size(r);
    cairo_set_line_width(cr, lw);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    set_color(r, cr);
    gboolean fill = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(r->fill));
    double x0 = MIN(r->sx, r->ex), y0 = MIN(r->sy, r->ey), w = fabs(r->ex - r->sx), h = fabs(r->ey - r->sy);
    double e[4] = {0, 0, 0, 0};

    switch (r->tool) {
    case T_HIGHLIGHT:
        cairo_set_operator(cr, CAIRO_OPERATOR_MULTIPLY);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE);
        /* fall through */
    case T_PEN:
        for (guint i = 0; i < r->pts->len; i += 2) {
            double x = g_array_index(r->pts, double, i), y = g_array_index(r->pts, double, i + 1);
            if (i == 0)
                cairo_move_to(cr, x, y);
            cairo_line_to(cr, x + (r->pts->len == 2 ? 0.01 : 0), y);
        }
        cairo_stroke_extents(cr, &e[0], &e[1], &e[2], &e[3]);
        cairo_stroke(cr);
        break;
    case T_LINE:
    case T_ARROW: {
        double ang = atan2(r->ey - r->sy, r->ex - r->sx), head = MAX(12.0, lw * 4);
        double tx = r->ex, ty = r->ey;
        if (r->tool == T_ARROW) {
            tx -= cos(ang) * head * 0.8;
            ty -= sin(ang) * head * 0.8;
        }
        cairo_move_to(cr, r->sx, r->sy);
        cairo_line_to(cr, tx, ty);
        cairo_stroke_extents(cr, &e[0], &e[1], &e[2], &e[3]);
        cairo_stroke(cr);
        if (r->tool == T_ARROW) {
            cairo_move_to(cr, r->ex, r->ey);
            cairo_line_to(cr, r->ex - head * cos(ang - 0.4), r->ey - head * sin(ang - 0.4));
            cairo_line_to(cr, r->ex - head * cos(ang + 0.4), r->ey - head * sin(ang + 0.4));
            cairo_close_path(cr);
            double f[4];
            cairo_fill_extents(cr, &f[0], &f[1], &f[2], &f[3]);
            cairo_fill(cr);
            e[0] = MIN(e[0], f[0]), e[1] = MIN(e[1], f[1]), e[2] = MAX(e[2], f[2]), e[3] = MAX(e[3], f[3]);
        }
        break;
    }
    case T_RECT:
    case T_ELLIPSE:
        if (r->tool == T_RECT) {
            cairo_rectangle(cr, x0, y0, w, h);
        } else if (w > 0 && h > 0) {
            cairo_save(cr);
            cairo_translate(cr, x0 + w / 2, y0 + h / 2);
            cairo_scale(cr, w / 2, h / 2);
            cairo_arc(cr, 0, 0, 1, 0, 2 * G_PI);
            cairo_restore(cr);
        }
        if (fill) {
            cairo_fill_extents(cr, &e[0], &e[1], &e[2], &e[3]);
            cairo_fill(cr);
        } else {
            cairo_stroke_extents(cr, &e[0], &e[1], &e[2], &e[3]);
            cairo_stroke(cr);
        }
        break;
    default:
        break;
    }
    cairo_destroy(cr);
    grow_box(r, e[0] - 2, e[1] - 2, e[2] + 2, e[3] + 2);
    gtk_widget_queue_draw(r->area);
}

static void place_text(Retouch *r, double x, double y)
{
    GtkWidget *d = gtk_dialog_new_with_buttons("Add Text", GTK_WINDOW(r->win), GTK_DIALOG_MODAL,
                                               "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_OK, NULL);
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *tv = gtk_text_view_new();
    gtk_container_add(GTK_CONTAINER(sw), tv);
    gtk_widget_set_size_request(sw, 360, 100);
    gtk_container_set_border_width(GTK_CONTAINER(sw), 8);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), sw, TRUE, TRUE, 0);
    gtk_widget_show_all(d);
    gtk_widget_grab_focus(tv);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
        GtkTextIter a, z;
        gtk_text_buffer_get_bounds(b, &a, &z);
        char *text = gtk_text_buffer_get_text(b, &a, &z, FALSE);
        if (*text) {
            stroke_begin(r);
            cairo_t *cr = cairo_create(r->surf);
            PangoLayout *l = pango_cairo_create_layout(cr);
            char *font = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(r->font));
            PangoFontDescription *fd = pango_font_description_from_string(font);
            /* the Size slider sets the text height in image pixels */
            pango_font_description_set_absolute_size(fd, opt_size(r) * PANGO_SCALE);
            pango_layout_set_font_description(l, fd);
            pango_layout_set_text(l, text, -1);
            PangoRectangle ink;
            pango_layout_get_pixel_extents(l, &ink, NULL);
            set_color(r, cr);
            cairo_move_to(cr, x, y);
            pango_cairo_show_layout(cr, l);
            grow_box(r, x + ink.x - 2, y + ink.y - 2, x + ink.x + ink.width + 2, y + ink.y + ink.height + 2);
            pango_font_description_free(fd);
            g_free(font);
            g_object_unref(l);
            cairo_destroy(cr);
            stroke_end(r);
        }
        g_free(text);
    }
    gtk_widget_destroy(d);
}

/* ---------- brushes ---------- */

static double brush_weight(double d, double rad, double hard)
{
    if (d >= rad)
        return 0;
    double inner = rad * hard;
    if (d <= inner)
        return 1;
    double t = (rad - d) / (rad - inner);
    return t * t * (3 - 2 * t);
}

/* Mean of the (2k+1)^2 neighbourhood read from the snapshot-free current surface copy tmp. */
static void box_mean(const guint32 *tmp, int tw, int th, int x, int y, int k, double *out)
{
    double c[4], acc[4] = {0, 0, 0, 0};
    int n = 0;
    for (int j = MAX(0, y - k); j <= MIN(th - 1, y + k); j++)
        for (int i = MAX(0, x - k); i <= MIN(tw - 1, x + k); i++) {
            unpack(tmp[(gsize)j * tw + i], c);
            for (int q = 0; q < 4; q++)
                acc[q] += c[q];
            n++;
        }
    for (int q = 0; q < 4; q++)
        out[q] = acc[q] / n;
}

static void dab(Retouch *r, double cx, double cy)
{
    double rad = opt_size(r) / 2, hard = opt_hard(r), str = opt_strength(r);
    int x0 = MAX(0, (int)floor(cx - rad)), x1 = MIN(r->iw - 1, (int)ceil(cx + rad));
    int y0 = MAX(0, (int)floor(cy - rad)), y1 = MIN(r->ih - 1, (int)ceil(cy + rad));
    if (x0 > x1 || y0 > y1)
        return;
    cairo_surface_flush(r->surf);

    /* neighbourhood filters need a stable copy of the area around the dab */
    guint32 *tmp = NULL;
    int m = 3, tx0 = 0, ty0 = 0, tw = 0, th = 0;
    if (r->tool == T_BLUR) {
        tx0 = MAX(0, x0 - m), ty0 = MAX(0, y0 - m);
        tw = MIN(r->iw, x1 + m + 1) - tx0, th = MIN(r->ih, y1 + m + 1) - ty0;
        tmp = grab(r->surf, tx0, ty0, tw, th);
    }

    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            double w = brush_weight(hypot(x + 0.5 - cx, y + 0.5 - cy), rad, hard) * str;
            if (w <= 0)
                continue;
            guint32 *p = pix(r->surf, x, y);
            double c[4], s[4];
            unpack(*p, c);
            switch (r->tool) {
            case T_CLONE: {
                int sx = CLAMP((int)(x + r->offx), 0, r->iw - 1), sy = CLAMP((int)(y + r->offy), 0, r->ih - 1);
                unpack(*pix(r->snap, sx, sy), s);
                for (int q = 0; q < 4; q++)
                    c[q] += (s[q] - c[q]) * w;
                break;
            }
            case T_BLUR:
                box_mean(tmp, tw, th, x - tx0, y - ty0, 2, s);
                for (int q = 0; q < 3; q++)
                    c[q] += (s[q] - c[q]) * w * 0.6;
                break;
            case T_LIGHTEN:
                for (int q = 0; q < 3; q++)
                    c[q] += (c[3] - c[q]) * w * 0.08;
                break;
            case T_DARKEN:
                for (int q = 0; q < 3; q++)
                    c[q] -= c[q] * w * 0.08;
                break;
            case T_SATURATE:
            case T_DESATURATE: {
                double l = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
                double k = r->tool == T_SATURATE ? 1 + w * 0.12 : 1 - w * 0.12;
                for (int q = 0; q < 3; q++)
                    c[q] = l + (c[q] - l) * k;
                break;
            }
            default:
                break;
            }
            *p = pack(r, c);
        }
    g_free(tmp);
    cairo_surface_mark_dirty_rectangle(r->surf, x0, y0, x1 - x0 + 1, y1 - y0 + 1);
    grow_box(r, x0, y0, x1 + 1, y1 + 1);
}

/* ---------- effect brushes ---------- */

/* The effect for one tile, from the stroke's snapshot plus a margin the filters need. */
static void effect_tile(Retouch *r, int tx, int ty)
{
    int x0 = tx * EFF_TILE, y0 = ty * EFF_TILE;
    int w = MIN(EFF_TILE, r->iw - x0), h = MIN(EFF_TILE, r->ih - y0);
    int m = r->tool == T_GRAIN ? 0 : (int)ceil(4 * r->e_radius) + 8;
    int rx = MAX(0, x0 - m), ry = MAX(0, y0 - m);
    int rw = MIN(r->iw, x0 + w + m) - rx, rh = MIN(r->ih, y0 + h + m) - ry;
    cairo_surface_flush(r->snap);
    GdkPixbuf *src = gdk_pixbuf_get_from_surface(r->snap, rx, ry, rw, rh), *res;
    if (r->tool == T_SHARPEN) {
        res = img_sharpen_local(src, r->e_amount / 100.0, r->e_radius);
    } else {
        res = gdk_pixbuf_copy(src);
        img_grain(res, rx, ry, r->e_size, r->e_amount, r->e_rough, r->e_mono);
    }
    int nc = gdk_pixbuf_get_n_channels(res), rs = gdk_pixbuf_get_rowstride(res);
    const guchar *px = gdk_pixbuf_read_pixels(res);
    cairo_surface_flush(r->eff);
    for (int y = 0; y < h; y++) {
        const guchar *p = px + (gsize)(y0 + y - ry) * rs + (gsize)(x0 - rx) * nc;
        guint32 *d = pix(r->eff, x0, y0 + y);
        for (int x = 0; x < w; x++, p += nc) {
            guint a = nc == 4 ? p[3] : 255;
            d[x] = a << 24 | ((p[0] * a + 127) / 255) << 16 | ((p[1] * a + 127) / 255) << 8 | ((p[2] * a + 127) / 255);
        }
    }
    cairo_surface_mark_dirty_rectangle(r->eff, x0, y0, w, h);
    g_object_unref(src);
    g_object_unref(res);
    r->tile_ok[(gsize)ty * r->ntx + tx] = 1;
}

static void effect_ensure(Retouch *r, int x0, int y0, int x1, int y1)
{
    for (int ty = y0 / EFF_TILE; ty <= y1 / EFF_TILE && ty < r->nty; ty++)
        for (int tx = x0 / EFF_TILE; tx <= x1 / EFF_TILE && tx < r->ntx; tx++)
            if (!r->tile_ok[(gsize)ty * r->ntx + tx])
                effect_tile(r, tx, ty);
}

static inline guint32 mix(guint32 a, guint32 b, guint k)   /* k in 0..255 */
{
    guint32 o = 0;
    for (int s = 0; s < 32; s += 8) {
        guint ca = (a >> s) & 255, cb = (b >> s) & 255;
        o |= ((ca * (255 - k) + cb * k + 127) / 255) << s;
    }
    return o;
}

/* Shows the effect under the brush: each pixel keeps the highest coverage of the stroke,
 * so dabs overlapping within one stroke do not pile up. */
static void effect_dab(Retouch *r, double cx, double cy)
{
    double rad = opt_size(r) / 2, hard = opt_hard(r);
    int x0 = MAX(0, (int)floor(cx - rad)), x1 = MIN(r->iw - 1, (int)ceil(cx + rad));
    int y0 = MAX(0, (int)floor(cy - rad)), y1 = MIN(r->ih - 1, (int)ceil(cy + rad));
    if (x0 > x1 || y0 > y1 || !r->eff)
        return;
    effect_ensure(r, x0, y0, x1, y1);
    cairo_surface_flush(r->surf);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            guint k = (guint)lround(255 * brush_weight(hypot(x + 0.5 - cx, y + 0.5 - cy), rad, hard));
            guint8 *c = r->cov + (gsize)y * r->iw + x;
            if (k <= *c)
                continue;
            *c = k;
            *pix(r->surf, x, y) = mix(*pix(r->snap, x, y), *pix(r->eff, x, y), k);
        }
    cairo_surface_mark_dirty_rectangle(r->surf, x0, y0, x1 - x0 + 1, y1 - y0 + 1);
    grow_box(r, x0, y0, x1 + 1, y1 + 1);
}

/* Applies the effect of the current tool to the whole image, as one undo step. */
static void effect_whole(Retouch *r)
{
    if (!is_effect(r->tool))
        return;
    GdkWindow *gw = gtk_widget_get_window(r->win);
    GdkCursor *cur = gdk_cursor_new_from_name(gdk_window_get_display(gw), "wait");
    gdk_window_set_cursor(gw, cur);
    g_object_unref(cur);
    while (gtk_events_pending())
        gtk_main_iteration();
    stroke_begin(r);
    effect_ensure(r, 0, 0, r->iw - 1, r->ih - 1);
    cairo_surface_flush(r->eff);
    guint32 *all = grab(r->eff, 0, 0, r->iw, r->ih);
    put(r->surf, all, 0, 0, r->iw, r->ih);
    g_free(all);
    grow_box(r, 0, 0, r->iw, r->ih);
    stroke_end(r);
    gdk_window_set_cursor(gw, NULL);
}

/* Lays dabs along the segment from the last dab, about five per brush width. */
static void stroke_to(Retouch *r, double x, double y)
{
    double dx = x - r->lx, dy = y - r->ly, d = hypot(dx, dy), step = MAX(1.0, opt_size(r) * 0.2);
    if (d < step)
        return;
    int n = (int)(d / step);
    for (int i = 1; i <= n; i++) {
        double t = i * step / d;
        double px = r->lx + dx * t, py = r->ly + dy * t;
        if (r->tool == T_HEAL) {
            g_array_append_val(r->pts, px);
            g_array_append_val(r->pts, py);
        } else if (is_effect(r->tool)) {
            effect_dab(r, px, py);
        } else {
            dab(r, px, py);
        }
    }
    r->lx += dx * n * step / d;
    r->ly += dy * n * step / d;
    gtk_widget_queue_draw(r->area);
}

/* ---------- healing ---------- */

/* Healing = copy texture from a source area, then add a smooth correction that
 * makes it match the colors around the blemish (membrane interpolation of the
 * boundary difference, solved with SOR on the masked pixels). */
static void heal(Retouch *r)
{
    double rad = opt_size(r) / 2;
    int n = r->pts->len / 2;
    if (!n)
        return;
    double mnx = 1e9, mny = 1e9, mxx = -1e9, mxy = -1e9;
    for (int i = 0; i < n; i++) {
        double x = g_array_index(r->pts, double, 2 * i), y = g_array_index(r->pts, double, 2 * i + 1);
        mnx = MIN(mnx, x), mny = MIN(mny, y), mxx = MAX(mxx, x), mxy = MAX(mxy, y);
    }
    int pad = 2;
    int x0 = MAX(0, (int)floor(mnx - rad) - pad), y0 = MAX(0, (int)floor(mny - rad) - pad);
    int x1 = MIN(r->iw, (int)ceil(mxx + rad) + pad + 1), y1 = MIN(r->ih, (int)ceil(mxy + rad) + pad + 1);
    int w = x1 - x0, h = y1 - y0;
    if (w < 3 || h < 3)
        return;

    guchar *mask = g_new0(guchar, (gsize)w * h);
    for (int i = 0; i < n; i++) {
        double cx = g_array_index(r->pts, double, 2 * i) - x0, cy = g_array_index(r->pts, double, 2 * i + 1) - y0;
        for (int y = MAX(1, (int)(cy - rad)); y <= MIN(h - 2, (int)(cy + rad + 1)); y++)
            for (int x = MAX(1, (int)(cx - rad)); x <= MIN(w - 2, (int)(cx + rad + 1)); x++)
                if (hypot(x + 0.5 - cx, y + 0.5 - cy) <= rad)
                    mask[(gsize)y * w + x] = 1;
    }

    cairo_surface_flush(r->snap);
    double ox, oy;
    if (r->src_set) {
        if (!r->off_valid) {
            r->offx = r->srcx - g_array_index(r->pts, double, 0);
            r->offy = r->srcy - g_array_index(r->pts, double, 1);
            r->off_valid = TRUE;
        }
        ox = r->offx, oy = r->offy;
    } else {
        /* try offsets around the area and keep the one whose border matches best */
        double best = G_MAXDOUBLE, span = MAX(w, h);
        ox = span, oy = 0;
        for (int ring = 1; ring <= 3; ring++)
            for (int a = 0; a < 16; a++) {
                double dist = span * (0.6 + 0.5 * ring), ang = a * G_PI / 8;
                int dx = (int)round(cos(ang) * dist), dy = (int)round(sin(ang) * dist);
                if (x0 + dx < 0 || y0 + dy < 0 || x1 + dx > r->iw || y1 + dy > r->ih)
                    continue;
                double ssd = 0;
                for (int y = 0; y < h; y += 2)
                    for (int x = 0; x < w; x += 2) {
                        if (mask[(gsize)y * w + x])
                            continue;
                        double t[4], s[4];
                        unpack(*pix(r->snap, x0 + x, y0 + y), t);
                        unpack(*pix(r->snap, x0 + x + dx, y0 + y + dy), s);
                        for (int q = 0; q < 3; q++)
                            ssd += (t[q] - s[q]) * (t[q] - s[q]);
                    }
                if (ssd < best)
                    best = ssd, ox = dx, oy = dy;
            }
    }

    /* d = target - source on the border, solved as a membrane inside the mask */
    int nc = r->alpha ? 4 : 3;
    gsize N = (gsize)w * h;
    float *d = g_new(float, N * nc), *src = g_new(float, N * nc);
    double sum[4] = {0, 0, 0, 0};
    int nb = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            double t[4], s[4];
            int sx = CLAMP(x0 + x + (int)ox, 0, r->iw - 1), sy = CLAMP(y0 + y + (int)oy, 0, r->ih - 1);
            unpack(*pix(r->snap, x0 + x, y0 + y), t);
            unpack(*pix(r->snap, sx, sy), s);
            gsize i = (gsize)y * w + x;
            for (int q = 0; q < nc; q++) {
                src[i * nc + q] = s[q];
                d[i * nc + q] = t[q] - s[q];
            }
            if (!mask[i]) {
                for (int q = 0; q < nc; q++)
                    sum[q] += t[q] - s[q];
                nb++;
            }
        }
    for (gsize i = 0; i < N; i++)
        if (mask[i])
            for (int q = 0; q < nc; q++)
                d[i * nc + q] = sum[q] / MAX(1, nb);
    int iters = CLAMP(2 * MAX(w, h), 60, 1500);
    for (int it = 0; it < iters; it++)
        for (int y = 1; y < h - 1; y++)
            for (int x = 1; x < w - 1; x++) {
                gsize i = (gsize)y * w + x;
                if (!mask[i])
                    continue;
                for (int q = 0; q < nc; q++) {
                    float avg = (d[(i - 1) * nc + q] + d[(i + 1) * nc + q] + d[(i - w) * nc + q] +
                                 d[(i + w) * nc + q]) * 0.25f;
                    d[i * nc + q] += 1.85f * (avg - d[i * nc + q]);
                }
            }

    cairo_surface_flush(r->surf);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            gsize i = (gsize)y * w + x;
            if (!mask[i])
                continue;
            double c[4];
            unpack(*pix(r->surf, x0 + x, y0 + y), c);
            for (int q = 0; q < nc; q++)
                c[q] = src[i * nc + q] + d[i * nc + q];
            *pix(r->surf, x0 + x, y0 + y) = pack(r, c);
        }
    cairo_surface_mark_dirty_rectangle(r->surf, x0, y0, w, h);
    grow_box(r, x0, y0, x1, y1);
    g_free(mask);
    g_free(d);
    g_free(src);
}

/* ---------- drawing ---------- */

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Retouch *r)
{
    int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    cairo_set_source_rgb(cr, 0.16, 0.16, 0.17);
    cairo_paint(cr);
    double s = view_scale(r), ox, oy;
    origin(r, &ox, &oy);
    cairo_save(cr);
    cairo_translate(cr, ox, oy);
    cairo_scale(cr, s, s);
    cairo_set_source_surface(cr, r->surf, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), s >= 3 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_GOOD);
    cairo_rectangle(cr, 0, 0, r->iw, r->ih);
    cairo_fill(cr);

    /* area painted so far by the healing brush */
    if (r->painting && r->tool == T_HEAL) {
        cairo_set_source_rgba(cr, 1, 0.2, 0.2, 0.4);
        double rad = opt_size(r) / 2;
        for (guint i = 0; i < r->pts->len; i += 2) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, g_array_index(r->pts, double, i), g_array_index(r->pts, double, i + 1), rad, 0, 2 * G_PI);
        }
        cairo_fill(cr);
    }
    cairo_restore(cr);

    if (r->mouse_in && !is_vector(r->tool)) {
        double rad = MAX(1.0, opt_size(r) / 2 * s);
        cairo_set_line_width(cr, 1);
        cairo_arc(cr, r->mx, r->my, rad, 0, 2 * G_PI);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.8);
        cairo_stroke(cr);
        cairo_arc(cr, r->mx, r->my, rad + 1, 0, 2 * G_PI);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.8);
        cairo_stroke(cr);
        if ((r->tool == T_CLONE || r->tool == T_HEAL) && r->src_set) {
            double sxw, syw;
            if (r->off_valid)
                sxw = r->mx + r->offx * s, syw = r->my + r->offy * s;
            else
                sxw = ox + r->srcx * s, syw = oy + r->srcy * s;
            cairo_move_to(cr, sxw - 8, syw);
            cairo_line_to(cr, sxw + 8, syw);
            cairo_move_to(cr, sxw, syw - 8);
            cairo_line_to(cr, sxw, syw + 8);
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_set_line_width(cr, 2);
            cairo_stroke_preserve(cr);
            cairo_set_source_rgb(cr, 0, 0, 0);
            cairo_set_line_width(cr, 1);
            cairo_stroke(cr);
            cairo_arc(cr, sxw, syw, rad, 0, 2 * G_PI);
            double dash[] = {4, 4};
            cairo_set_dash(cr, dash, 2, 0);
            cairo_stroke(cr);
            cairo_set_dash(cr, NULL, 0, 0);
        }
    }
    (void)aw;
    (void)ah;
    return TRUE;
}

/* ---------- input ---------- */

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Retouch *r)
{
    gtk_widget_grab_focus(w);
    if (e->type != GDK_BUTTON_PRESS)
        return TRUE;
    if (e->button == 2 || (e->button == 1 && r->space)) {
        if (r->fit) {
            r->zoom = view_scale(r);
            r->fit = FALSE;
        }
        r->panning = TRUE;
        r->px = e->x, r->py = e->y, r->pcx = r->cx, r->pcy = r->cy;
        return TRUE;
    }
    if (e->button != 1)
        return TRUE;
    double ix, iy;
    to_image(r, e->x, e->y, &ix, &iy);

    if (e->state & GDK_CONTROL_MASK && (r->tool == T_CLONE || r->tool == T_HEAL)) {
        r->src_set = TRUE;
        r->off_valid = FALSE;
        r->srcx = ix, r->srcy = iy;
        update_status(r);
        return TRUE;
    }
    if (r->tool == T_TEXT) {
        place_text(r, ix, iy);
        return TRUE;
    }
    if (r->tool == T_CLONE && !r->src_set) {
        gtk_label_set_text(GTK_LABEL(r->status), "Ctrl+click on the image to choose the clone source first.");
        return TRUE;
    }

    stroke_begin(r);
    r->painting = TRUE;
    r->sx = r->ex = r->lx = ix;
    r->sy = r->ey = r->ly = iy;
    g_array_set_size(r->pts, 0);
    g_array_append_val(r->pts, ix);
    g_array_append_val(r->pts, iy);
    if (r->tool == T_CLONE && !r->off_valid) {
        r->offx = r->srcx - ix;
        r->offy = r->srcy - iy;
        r->off_valid = TRUE;
    }
    if (is_vector(r->tool))
        redraw_vector(r);
    else if (is_effect(r->tool))
        effect_dab(r, ix, iy);
    else if (r->tool != T_HEAL)
        dab(r, ix, iy);
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Retouch *r)
{
    r->mx = e->x, r->my = e->y;
    r->mouse_in = TRUE;
    if (r->panning) {
        double s = view_scale(r);
        r->cx = r->pcx - (e->x - r->px) / s;
        r->cy = r->pcy - (e->y - r->py) / s;
    } else if (r->painting) {
        double ix, iy;
        to_image(r, e->x, e->y, &ix, &iy);
        if (is_vector(r->tool)) {
            if ((r->tool == T_LINE || r->tool == T_ARROW) && (e->state & GDK_SHIFT_MASK)) {
                /* Shift snaps lines to 45° steps */
                double ang = round(atan2(iy - r->sy, ix - r->sx) / (G_PI / 4)) * (G_PI / 4);
                double len = hypot(ix - r->sx, iy - r->sy);
                ix = r->sx + cos(ang) * len, iy = r->sy + sin(ang) * len;
            }
            r->ex = ix, r->ey = iy;
            if (r->tool == T_PEN || r->tool == T_HIGHLIGHT) {
                g_array_append_val(r->pts, ix);
                g_array_append_val(r->pts, iy);
            }
            redraw_vector(r);
        } else {
            stroke_to(r, ix, iy);
        }
    }
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, Retouch *r)
{
    if (r->panning) {
        r->panning = FALSE;
        return TRUE;
    }
    if (!r->painting || e->button != 1)
        return TRUE;
    r->painting = FALSE;
    if (r->tool == T_HEAL) {
        GdkWindow *gw = gtk_widget_get_window(r->win);
        GdkCursor *c = gdk_cursor_new_from_name(gdk_window_get_display(gw), "wait");
        gdk_window_set_cursor(gw, c);
        g_object_unref(c);
        while (gtk_events_pending())
            gtk_main_iteration();
        heal(r);
        gdk_window_set_cursor(gw, NULL);
    }
    stroke_end(r);
    return TRUE;
}

static gboolean on_leave(GtkWidget *w, GdkEventCrossing *e, Retouch *r)
{
    r->mouse_in = FALSE;
    gtk_widget_queue_draw(w);
    return FALSE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, Retouch *r)
{
    if (e->direction == GDK_SCROLL_UP)
        zoom_at(r, 1.25, e->x, e->y);
    else if (e->direction == GDK_SCROLL_DOWN)
        zoom_at(r, 0.8, e->x, e->y);
    return TRUE;
}

/* an optional row of the options grid: the control and its label */
static void show_row(GtkWidget *w, gboolean on)
{
    gtk_widget_set_visible(w, on);
    gtk_widget_set_visible(g_object_get_data(G_OBJECT(w), "row-label"), on);
}

static void select_tool(Retouch *r, Tool t)
{
    /* default sizes suit a ~1500 px image; scale them so lines stay visible on large photos */
    double k = MAX(1.0, MAX(r->iw, r->ih) / 1500.0);
    r->tool = t;
    gtk_range_set_value(GTK_RANGE(r->size), MIN(500, round(tools[t].size * k)));
    gtk_range_set_value(GTK_RANGE(r->hard), tools[t].hardness);
    gtk_range_set_value(GTK_RANGE(r->strength), tools[t].strength);
    gtk_label_set_text(GTK_LABEL(r->hint), tools[t].hint);
    gboolean drawing = is_vector(t);
    /* only the options the tool uses are shown */
    show_row(r->color, drawing);
    show_row(r->font, t == T_TEXT);
    gtk_widget_set_visible(r->fill, t == T_RECT || t == T_ELLIPSE);
    gtk_widget_set_sensitive(r->hard, !drawing && t != T_HEAL);
    show_row(r->eff_radius, t == T_SHARPEN);
    show_row(r->grain_size, t == T_GRAIN);
    show_row(r->rough, t == T_GRAIN);
    gtk_widget_set_visible(r->mono, t == T_GRAIN);
    gtk_widget_set_visible(r->whole, is_effect(t));
    if (t == T_SHARPEN)
        gtk_range_set_value(GTK_RANGE(r->eff_radius), 1.2);
    if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(r->btn[t])))
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->btn[t]), TRUE);
    update_status(r);
}

static void on_tool(GtkToggleButton *b, Retouch *r)
{
    if (!gtk_toggle_button_get_active(b))
        return;
    select_tool(r, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "tool")));
}

static void finish(Retouch *r, gboolean apply)
{
    if (apply && r->modified && r->done) {
        cairo_surface_flush(r->surf);
        r->done(gdk_pixbuf_get_from_surface(r->surf, 0, 0, r->iw, r->ih), r->data);
    }
    r->modified = FALSE;
    gtk_widget_destroy(r->win);
}

static void on_apply(GtkButton *b, Retouch *r) { finish(r, TRUE); }
static void on_cancel(GtkButton *b, Retouch *r) { gtk_window_close(GTK_WINDOW(r->win)); }
static void on_undo(GtkButton *b, Retouch *r) { act_undo(r); }
static void on_redo(GtkButton *b, Retouch *r) { act_redo(r); }
static void on_fit(GtkButton *b, Retouch *r) { r->fit = TRUE; update_status(r); }
static void on_whole(GtkButton *b, Retouch *r) { effect_whole(r); }

/* The whole image back to how it was when the board opened, as one undo step. */
static void on_restore(GtkButton *b, Retouch *r)
{
    if (r->painting)
        return;
    stroke_begin(r);
    cairo_surface_flush(r->orig);
    guint32 *all = grab(r->orig, 0, 0, r->iw, r->ih);
    put(r->surf, all, 0, 0, r->iw, r->ih);
    g_free(all);
    grow_box(r, 0, 0, r->iw, r->ih);
    stroke_end(r);
}

static void on_actual(GtkButton *b, Retouch *r)
{
    r->fit = FALSE;
    r->zoom = 1.0;
    update_status(r);
}

static void on_opt_changed(GtkRange *rg, Retouch *r)
{
    update_status(r);
}

static void on_area_size(GtkWidget *w, GdkRectangle *a, Retouch *r)
{
    update_status(r);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Retouch *r)
{
    gboolean ctrl = (e->state & GDK_CONTROL_MASK) != 0;
    if (gtk_window_get_focus(GTK_WINDOW(r->win)) && GTK_IS_ENTRY(gtk_window_get_focus(GTK_WINDOW(r->win))))
        return FALSE;
    switch (e->keyval) {
    case GDK_KEY_space: r->space = TRUE; return TRUE;
    case GDK_KEY_bracketleft: gtk_range_set_value(GTK_RANGE(r->size), opt_size(r) / 1.2); return TRUE;
    case GDK_KEY_bracketright: gtk_range_set_value(GTK_RANGE(r->size), opt_size(r) * 1.2 + 1); return TRUE;
    case GDK_KEY_z: case GDK_KEY_Z:
        if (ctrl) {
            if (e->state & GDK_SHIFT_MASK)
                act_redo(r);
            else
                act_undo(r);
            return TRUE;
        }
        break;
    case GDK_KEY_y:
        if (ctrl) {
            act_redo(r);
            return TRUE;
        }
        break;
    case GDK_KEY_Return: case GDK_KEY_KP_Enter:
        if (ctrl) {
            finish(r, TRUE);
            return TRUE;
        }
        break;
    case GDK_KEY_0: r->fit = TRUE; update_status(r); return TRUE;
    case GDK_KEY_1: on_actual(NULL, r); return TRUE;
    case GDK_KEY_plus: case GDK_KEY_KP_Add: case GDK_KEY_equal:
        zoom_at(r, 1.25, gtk_widget_get_allocated_width(r->area) / 2.0, gtk_widget_get_allocated_height(r->area) / 2.0);
        return TRUE;
    case GDK_KEY_minus: case GDK_KEY_KP_Subtract:
        zoom_at(r, 0.8, gtk_widget_get_allocated_width(r->area) / 2.0, gtk_widget_get_allocated_height(r->area) / 2.0);
        return TRUE;
    case GDK_KEY_Escape: gtk_window_close(GTK_WINDOW(r->win)); return TRUE;
    }
    return FALSE;
}

static gboolean on_key_release(GtkWidget *w, GdkEventKey *e, Retouch *r)
{
    if (e->keyval == GDK_KEY_space)
        r->space = FALSE;
    return FALSE;
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, Retouch *r)
{
    if (!r->modified)
        return FALSE;
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(r->win), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
                                          GTK_BUTTONS_NONE, "Apply the retouching to the image?");
    gtk_dialog_add_buttons(GTK_DIALOG(d), "_Discard", GTK_RESPONSE_NO, "_Cancel", GTK_RESPONSE_CANCEL,
                           "_Apply", GTK_RESPONSE_YES, NULL);
    int resp = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    if (resp == GTK_RESPONSE_YES)
        finish(r, TRUE);
    else if (resp == GTK_RESPONSE_NO)
        return FALSE;
    return TRUE;
}

static void on_destroy(GtkWidget *w, Retouch *r)
{
    g_slist_free_full(r->undo, patch_free);
    g_slist_free_full(r->redo, patch_free);
    cairo_surface_destroy(r->surf);
    cairo_surface_destroy(r->orig);
    if (r->snap)
        cairo_surface_destroy(r->snap);
    effect_free(r);
    g_array_unref(r->pts);
    g_free(r);
}

/* ---------- window ---------- */

static GtkWidget *labeled(GtkWidget *grid, int row, const char *label, GtkWidget *w)
{
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), w, 1, row, 1, 1);
    gtk_widget_set_hexpand(w, TRUE);
    g_object_set_data(G_OBJECT(w), "row-label", l);
    return w;
}

static GtkWidget *opt_scale(double min, double max)
{
    GtkWidget *s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min, max, 1);
    gtk_scale_set_digits(GTK_SCALE(s), 0);
    gtk_scale_set_value_pos(GTK_SCALE(s), GTK_POS_RIGHT);
    return s;
}

void retouch_open(GtkWindow *parent, GdkPixbuf *img, int start_tool, RetouchDone done, gpointer data)
{
    Retouch *r = g_new0(Retouch, 1);
    r->done = done;
    r->data = data;
    r->fit = TRUE;
    r->zoom = 1;
    r->iw = gdk_pixbuf_get_width(img);
    r->ih = gdk_pixbuf_get_height(img);
    r->alpha = gdk_pixbuf_get_has_alpha(img);
    r->surf = pixbuf_to_surface(img);
    r->orig = dup_surface(r->surf);
    r->pts = g_array_new(FALSE, FALSE, sizeof(double));

    r->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(r->win), "Retouch Board – " APP_NAME);
    gtk_window_set_transient_for(GTK_WINDOW(r->win), parent);
    gtk_window_set_modal(GTK_WINDOW(r->win), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(r->win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(r->win), 1250, 820);

    /* left panel: tools and options */
    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(panel), 8);
    gtk_widget_set_size_request(panel, 260, -1);
    GtkWidget *hd = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(hd), "<b>Drawing</b>");
    gtk_widget_set_halign(hd, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(panel), hd, FALSE, FALSE, 2);
    GtkWidget *tgrid = NULL;
    GSList *group = NULL;
    for (int t = 0; t < N_TOOLS; t++) {
        if (t == T_PEN || t == T_CLONE) {
            if (t == T_CLONE) {
                GtkWidget *h2 = gtk_label_new(NULL);
                gtk_label_set_markup(GTK_LABEL(h2), "<b>Retouching</b>");
                gtk_widget_set_halign(h2, GTK_ALIGN_START);
                gtk_box_pack_start(GTK_BOX(panel), h2, FALSE, FALSE, 6);
            }
            tgrid = gtk_grid_new();
            gtk_grid_set_column_homogeneous(GTK_GRID(tgrid), TRUE);
            gtk_grid_set_row_spacing(GTK_GRID(tgrid), 3);
            gtk_grid_set_column_spacing(GTK_GRID(tgrid), 3);
            gtk_box_pack_start(GTK_BOX(panel), tgrid, FALSE, FALSE, 0);
        }
        GtkWidget *b = gtk_radio_button_new_with_label(group, tools[t].name);
        group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(b));
        gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(b), FALSE);
        gtk_widget_set_tooltip_text(b, tools[t].hint);
        g_object_set_data(G_OBJECT(b), "tool", GINT_TO_POINTER(t));
        g_signal_connect(b, "toggled", G_CALLBACK(on_tool), r);
        int idx = t < T_CLONE ? t : t - T_CLONE;
        gtk_grid_attach(GTK_GRID(tgrid), b, idx % 2, idx / 2, 1, 1);
        r->btn[t] = b;
    }
    /* not a brush: one click, the whole image */
    GtkWidget *restore = gtk_button_new_with_label("Restore Original");
    gtk_widget_set_tooltip_text(restore, "Back to the image as it was when the board opened (Ctrl+Z undoes it)");
    gtk_widget_set_focus_on_click(restore, FALSE);
    g_signal_connect(restore, "clicked", G_CALLBACK(on_restore), r);
    gtk_grid_attach(GTK_GRID(tgrid), restore, (N_TOOLS - T_CLONE) % 2, (N_TOOLS - T_CLONE) / 2, 1, 1);

    GtkWidget *h3 = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(h3), "<b>Options</b>");
    gtk_widget_set_halign(h3, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(panel), h3, FALSE, FALSE, 6);
    GtkWidget *og = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(og), 4);
    gtk_grid_set_column_spacing(GTK_GRID(og), 8);
    r->size = labeled(og, 0, "Size", opt_scale(1, 500));
    r->hard = labeled(og, 1, "Hardness", opt_scale(0, 100));
    r->strength = labeled(og, 2, "Strength", opt_scale(1, 100));
    GdkRGBA red = {0.9, 0.1, 0.1, 1};
    r->color = labeled(og, 3, "Color", gtk_color_button_new_with_rgba(&red));
    gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(r->color), TRUE);
    r->font = labeled(og, 4, "Font", gtk_font_button_new_with_font("Sans Bold 12"));
    gtk_font_button_set_show_size(GTK_FONT_BUTTON(r->font), FALSE);
    r->fill = gtk_check_button_new_with_label("Fill shapes");
    gtk_grid_attach(GTK_GRID(og), r->fill, 1, 5, 1, 1);
    /* effect brushes; shown only for their tools */
    r->eff_radius = labeled(og, 6, "Radius (px)", gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.3, 8, 0.1));
    gtk_widget_set_tooltip_text(r->eff_radius, "Size of the details sharpened");
    r->grain_size = labeled(og, 7, "Grain size (px)", gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.5, 8, 0.1));
    gtk_range_set_value(GTK_RANGE(r->grain_size), 1.5);
    r->rough = labeled(og, 8, "Roughness", opt_scale(0, 100));
    gtk_range_set_value(GTK_RANGE(r->rough), 50);
    gtk_widget_set_tooltip_text(r->rough, "Adds a finer layer of grain: 0 = soft and even, 100 = gritty");
    for (int i = 0; i < 2; i++) {
        GtkWidget *sc = i ? r->grain_size : r->eff_radius;
        gtk_scale_set_digits(GTK_SCALE(sc), 1);
        gtk_scale_set_value_pos(GTK_SCALE(sc), GTK_POS_RIGHT);
    }
    r->mono = gtk_check_button_new_with_label("Monochrome grain");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->mono), TRUE);
    gtk_widget_set_tooltip_text(r->mono, "Off: color grain, as in color film");
    gtk_grid_attach(GTK_GRID(og), r->mono, 1, 9, 1, 1);
    r->whole = gtk_button_new_with_mnemonic("Apply to _Whole Image");
    gtk_widget_set_tooltip_text(r->whole, "The effect with the current settings on the entire image (one undo step)");
    g_signal_connect(r->whole, "clicked", G_CALLBACK(on_whole), r);
    gtk_grid_attach(GTK_GRID(og), r->whole, 0, 10, 2, 1);
    GtkWidget *opt_rows[] = {r->eff_radius, r->grain_size, r->rough, r->color, r->font};
    for (gsize i = 0; i < G_N_ELEMENTS(opt_rows); i++) {
        gtk_widget_set_no_show_all(opt_rows[i], TRUE);
        gtk_widget_set_no_show_all(g_object_get_data(G_OBJECT(opt_rows[i]), "row-label"), TRUE);
    }
    gtk_widget_set_no_show_all(r->mono, TRUE);
    gtk_widget_set_no_show_all(r->fill, TRUE);
    gtk_widget_set_no_show_all(r->whole, TRUE);
    gtk_box_pack_start(GTK_BOX(panel), og, FALSE, FALSE, 0);
    r->hint = gtk_label_new("");
    gtk_label_set_line_wrap(GTK_LABEL(r->hint), TRUE);
    gtk_label_set_xalign(GTK_LABEL(r->hint), 0);
    gtk_label_set_max_width_chars(GTK_LABEL(r->hint), 30);
    gtk_style_context_add_class(gtk_widget_get_style_context(r->hint), "dim-label");
    gtk_box_pack_start(GTK_BOX(panel), r->hint, FALSE, FALSE, 6);
    GtkWidget *keys = gtk_label_new("Wheel: zoom   Space/middle drag: pan\n[ ]: brush size   Ctrl+Z / Ctrl+Y: undo/redo");
    gtk_label_set_xalign(GTK_LABEL(keys), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(keys), "dim-label");
    gtk_box_pack_end(GTK_BOX(panel), keys, FALSE, FALSE, 0);

    /* right: canvas, then a button bar */
    r->area = gtk_drawing_area_new();
    gtk_widget_set_can_focus(r->area, TRUE);
    gtk_widget_set_hexpand(r->area, TRUE);
    gtk_widget_set_vexpand(r->area, TRUE);
    gtk_widget_add_events(r->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
                                       GDK_SCROLL_MASK | GDK_LEAVE_NOTIFY_MASK);
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
    struct { const char *label; GCallback cb; } bb[] = {
        {"Undo", G_CALLBACK(on_undo)}, {"Redo", G_CALLBACK(on_redo)},
        {"Fit", G_CALLBACK(on_fit)}, {"100%", G_CALLBACK(on_actual)},
    };
    for (gsize i = 0; i < G_N_ELEMENTS(bb); i++) {
        GtkWidget *b = gtk_button_new_with_label(bb[i].label);
        g_signal_connect(b, "clicked", bb[i].cb, r);
        gtk_box_pack_start(GTK_BOX(bar), b, FALSE, FALSE, 0);
    }
    r->status = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(r->status), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(bar), r->status, TRUE, TRUE, 6);
    GtkWidget *cancel = gtk_button_new_with_mnemonic("_Cancel");
    GtkWidget *apply = gtk_button_new_with_mnemonic("_Apply");
    gtk_style_context_add_class(gtk_widget_get_style_context(apply), "suggested-action");
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel), r);
    g_signal_connect(apply, "clicked", G_CALLBACK(on_apply), r);
    gtk_box_pack_end(GTK_BOX(bar), apply, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), cancel, FALSE, FALSE, 0);

    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(right), r->area, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(right), bar, FALSE, FALSE, 0);
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *psw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(psw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(psw), panel);
    /* the sliders' hexpand would otherwise widen the panel too when the window grows */
    gtk_widget_set_hexpand(psw, FALSE);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(psw), TRUE);
    gtk_scrolled_window_set_max_content_width(GTK_SCROLLED_WINDOW(psw), 320);
    gtk_box_pack_start(GTK_BOX(hbox), psw, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), right, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(r->win), hbox);

    g_signal_connect(r->area, "draw", G_CALLBACK(on_draw), r);
    g_signal_connect(r->area, "button-press-event", G_CALLBACK(on_press), r);
    g_signal_connect(r->area, "button-release-event", G_CALLBACK(on_release), r);
    g_signal_connect(r->area, "motion-notify-event", G_CALLBACK(on_motion), r);
    g_signal_connect(r->area, "leave-notify-event", G_CALLBACK(on_leave), r);
    g_signal_connect(r->area, "scroll-event", G_CALLBACK(on_scroll), r);
    g_signal_connect(r->size, "value-changed", G_CALLBACK(on_opt_changed), r);
    g_signal_connect(r->area, "size-allocate", G_CALLBACK(on_area_size), r);
    g_signal_connect(r->win, "key-press-event", G_CALLBACK(on_key), r);
    g_signal_connect(r->win, "key-release-event", G_CALLBACK(on_key_release), r);
    g_signal_connect(r->win, "delete-event", G_CALLBACK(on_delete), r);
    g_signal_connect(r->win, "destroy", G_CALLBACK(on_destroy), r);

    static const Tool start[] = {T_PEN, T_CLONE, T_HEAL, T_BLUR};
    select_tool(r, start[CLAMP(start_tool, 0, (int)G_N_ELEMENTS(start) - 1)]);
    gtk_widget_show_all(r->win);
    gtk_widget_grab_focus(r->area);
}
