/* qrboard.c - QR Code board: drag a rectangle on the image, the QR codes inside it are read
 * with zbar (loaded at run time, like LittleCMS). A link is shown and opened only after the
 * user confirms; anything else (text, Wi-Fi, contact, e-mail, phone, place, event) is shown
 * field by field, with the raw text. */
#include "common.h"
#include <dlfcn.h>
#include <math.h>
#include <string.h>

/* ---------- zbar at run time ---------- */

enum { ZBAR_NONE = 0, ZBAR_QRCODE = 64, ZBAR_CFG_ENABLE = 0 };

static struct {
    gboolean ok;
    void *(*scanner_create)(void);
    void (*scanner_destroy)(void *);
    int (*set_config)(void *, int, int, int);
    void *(*image_create)(void);
    void (*image_destroy)(void *);
    void (*set_format)(void *, unsigned long);
    void (*set_size)(void *, unsigned, unsigned);
    void (*set_data)(void *, const void *, unsigned long, void (*)(void *));
    int (*scan)(void *, void *);
    const void *(*first)(const void *);
    const void *(*next)(const void *);
    int (*type)(const void *);
    const char *(*data)(const void *);
    unsigned (*data_len)(const void *);
    unsigned (*loc_size)(const void *);
    int (*loc_x)(const void *, unsigned);
    int (*loc_y)(const void *, unsigned);
} zb;

static gpointer zbar_load(gpointer unused)
{
    void *h = dlopen("libzbar.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!h)
        return NULL;
#define SYM(f, n) (*(void **)&zb.f = dlsym(h, n))
    gboolean ok = SYM(scanner_create, "zbar_image_scanner_create") && SYM(scanner_destroy, "zbar_image_scanner_destroy") &&
                  SYM(set_config, "zbar_image_scanner_set_config") && SYM(image_create, "zbar_image_create") &&
                  SYM(image_destroy, "zbar_image_destroy") && SYM(set_format, "zbar_image_set_format") &&
                  SYM(set_size, "zbar_image_set_size") && SYM(set_data, "zbar_image_set_data") &&
                  SYM(scan, "zbar_scan_image") && SYM(first, "zbar_image_first_symbol") &&
                  SYM(next, "zbar_symbol_next") && SYM(type, "zbar_symbol_get_type") &&
                  SYM(data, "zbar_symbol_get_data") && SYM(data_len, "zbar_symbol_get_data_length") &&
                  SYM(loc_size, "zbar_symbol_get_loc_size") && SYM(loc_x, "zbar_symbol_get_loc_x") &&
                  SYM(loc_y, "zbar_symbol_get_loc_y");
#undef SYM
    zb.ok = ok;
    return NULL;
}

gboolean qr_available(void)
{
    static GOnce once = G_ONCE_INIT;
    g_once(&once, zbar_load, NULL);
    return zb.ok;
}

/* ---------- decoding ---------- */

typedef struct {
    char *text;        /* UTF-8 */
    int n;             /* corners found, image coordinates */
    double x[4], y[4];
} QrCode;

static void qr_code_free(gpointer p)
{
    QrCode *q = p;
    g_free(q->text);
    g_free(q);
}

/* Gray levels of pb, optionally inverted (zbar only sees dark codes on light ground). */
static guchar *gray_of(GdkPixbuf *pb, gboolean invert)
{
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), rs = gdk_pixbuf_get_rowstride(pb);
    int nc = gdk_pixbuf_get_n_channels(pb);
    const guchar *px = gdk_pixbuf_read_pixels(pb);
    guchar *g = g_malloc((gsize)w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const guchar *p = px + (gsize)y * rs + (gsize)x * nc;
            int v = (p[0] * 299 + p[1] * 587 + p[2] * 114) / 1000;
            if (nc == 4)   /* transparent areas count as white */
                v = (v * p[3] + 255 * (255 - p[3])) / 255;
            g[(gsize)y * w + x] = invert ? 255 - v : v;
        }
    return g;
}

/* One zbar pass; new codes are added to out, their corners mapped by scale and offset. */
static void scan_once(GdkPixbuf *pb, gboolean invert, double scale, double ox, double oy, GPtrArray *out)
{
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    guchar *g = gray_of(pb, invert);
    void *sc = zb.scanner_create();
    zb.set_config(sc, ZBAR_NONE, ZBAR_CFG_ENABLE, 0);
    zb.set_config(sc, ZBAR_QRCODE, ZBAR_CFG_ENABLE, 1);
    void *im = zb.image_create();
    zb.set_format(im, 'Y' | '8' << 8 | '0' << 16 | (unsigned long)'0' << 24);
    zb.set_size(im, w, h);
    zb.set_data(im, g, (unsigned long)w * h, NULL);
    if (zb.scan(sc, im) > 0)
        for (const void *s = zb.first(im); s; s = zb.next(s)) {
            if (zb.type(s) != ZBAR_QRCODE)
                continue;
            const char *d = zb.data(s);
            unsigned len = zb.data_len(s);
            char *t = g_utf8_validate(d, len, NULL) ? g_strndup(d, len)
                                                     : g_convert(d, len, "UTF-8", "ISO-8859-1", NULL, NULL, NULL);
            if (!t)
                continue;
            gboolean dup = FALSE;
            for (guint i = 0; i < out->len && !dup; i++)
                dup = !strcmp(((QrCode *)g_ptr_array_index(out, i))->text, t);
            if (dup) {
                g_free(t);
                continue;
            }
            QrCode *q = g_new0(QrCode, 1);
            q->text = t;
            unsigned n = zb.loc_size(s);
            /* the four outer corners: zbar lists them in order for a QR code */
            q->n = n >= 4 ? 4 : 0;
            for (int i = 0; i < q->n; i++) {
                q->x[i] = ox + zb.loc_x(s, i) / scale;
                q->y[i] = oy + zb.loc_y(s, i) / scale;
            }
            g_ptr_array_add(out, q);
        }
    zb.image_destroy(im);
    zb.scanner_destroy(sc);
    g_free(g);
}

/* The QR codes in the rectangle of img: as it is, enlarged when small, and inverted. */
static GPtrArray *qr_scan(GdkPixbuf *img, int x, int y, int w, int h)
{
    GPtrArray *out = g_ptr_array_new_with_free_func(qr_code_free);
    if (!qr_available() || w < 8 || h < 8)
        return out;
    GdkPixbuf *sub = gdk_pixbuf_new_subpixbuf(img, x, y, w, h);
    static const double scales[] = {1, 2, 3, 0.5};
    for (gsize i = 0; i < G_N_ELEMENTS(scales) && !out->len; i++) {
        double s = scales[i];
        if ((s > 1 && MIN(w, h) * s > 2400) || (s < 1 && MIN(w, h) < 1200))
            continue;
        GdkPixbuf *pb = s == 1 ? g_object_ref(sub)
                               : gdk_pixbuf_scale_simple(sub, MAX(8, (int)(w * s)), MAX(8, (int)(h * s)),
                                                         s > 1 ? GDK_INTERP_BILINEAR : GDK_INTERP_HYPER);
        for (int inv = 0; inv < 2 && !out->len; inv++)
            scan_once(pb, inv, s, x, y, out);
        g_object_unref(pb);
    }
    g_object_unref(sub);
    return out;
}

/* ---------- what the text means ---------- */

/* An http, https or ftp address (or one starting with www.), as an address a browser opens. */
static char *link_of(const char *text)
{
    char *t = g_strstrip(g_strdup(text));
    char *r = NULL;
    if (*t && !strpbrk(t, " \t\r\n")) {
        char *scheme = g_uri_parse_scheme(t);
        if (scheme && (!g_ascii_strcasecmp(scheme, "http") || !g_ascii_strcasecmp(scheme, "https") ||
                       !g_ascii_strcasecmp(scheme, "ftp")))
            r = g_strdup(t);
        else if (!scheme && !g_ascii_strncasecmp(t, "www.", 4) && strchr(t + 4, '.'))
            r = g_strconcat("https://", t, NULL);
        g_free(scheme);
        if (r && !g_uri_is_valid(r, G_URI_FLAGS_PARSE_RELAXED, NULL))
            g_clear_pointer(&r, g_free);
    }
    g_free(t);
    return r;
}

static char *link_host(const char *link)
{
    GUri *u = g_uri_parse(link, G_URI_FLAGS_PARSE_RELAXED, NULL);
    char *h = u && g_uri_get_host(u) ? g_strdup(g_uri_get_host(u)) : NULL;
    if (u)
        g_uri_unref(u);
    return h;
}

typedef struct {
    const char *kind;
    GPtrArray *fields;   /* label, value, label, value... */
} Meaning;

static void field(Meaning *m, const char *label, const char *value)
{
    if (value && *value) {
        g_ptr_array_add(m->fields, g_strdup(label));
        g_ptr_array_add(m->fields, g_strdup(value));
    }
}

/* KEY:value;KEY:value;; as in WIFI: and MECARD:, with \ escaping ; , : and \ */
static char *mecard_get(const char *body, const char *key)
{
    gsize kl = strlen(key);
    const char *p = body;
    while (*p) {
        gboolean match = !g_ascii_strncasecmp(p, key, kl) && p[kl] == ':';
        const char *v = p + (match ? kl + 1 : 0);
        GString *s = g_string_new(NULL);
        while (*v && *v != ';') {
            if (*v == '\\' && v[1])
                v++;
            g_string_append_c(s, *v++);
        }
        if (match)
            return g_string_free(s, FALSE);
        g_string_free(s, TRUE);
        p = *v ? v + 1 : v;
    }
    return NULL;
}

static void mecard_field(Meaning *m, const char *body, const char *key, const char *label)
{
    char *v = mecard_get(body, key);
    field(m, label, v);
    g_free(v);
}

/* vCard and iCalendar lines: NAME;params:value, folded lines joined. */
static void vlines(Meaning *m, const char *text, const char *const *keys, const char *const *labels)
{
    char *unfolded = g_strdup(text);
    GString *s = g_string_new(NULL);
    for (const char *p = unfolded; *p; p++) {
        if ((*p == '\r' || *p == '\n') && (p[1] == ' ' || p[1] == '\t' || (*p == '\r' && p[1] == '\n' && (p[2] == ' ' || p[2] == '\t')))) {
            p += *p == '\r' && p[1] == '\n' ? 2 : 1;
            continue;
        }
        g_string_append_c(s, *p);
    }
    char **lines = g_strsplit_set(s->str, "\r\n", -1);
    for (int i = 0; lines[i]; i++) {
        char *colon = strchr(lines[i], ':');
        if (!colon)
            continue;
        *colon = 0;
        char *name = lines[i], *semi = strchr(name, ';');
        if (semi)
            *semi = 0;
        for (int k = 0; keys[k]; k++)
            if (!g_ascii_strcasecmp(name, keys[k])) {
                char *v = g_strdup(colon + 1);
                if (!g_ascii_strcasecmp(keys[k], "N") || !g_ascii_strcasecmp(keys[k], "ADR")) {
                    char **parts = g_strsplit(v, ";", -1);
                    GString *j = g_string_new(NULL);
                    for (int q = 0; parts[q]; q++)
                        if (*g_strstrip(parts[q]))
                            g_string_append_printf(j, "%s%s", j->len ? " " : "", parts[q]);
                    g_strfreev(parts);
                    g_free(v);
                    v = g_string_free(j, FALSE);
                }
                char *e = g_strcompress(v);   /* \n and \, in values */
                field(m, labels[k], e);
                g_free(e);
                g_free(v);
            }
    }
    g_strfreev(lines);
    g_string_free(s, TRUE);
    g_free(unfolded);
}

static gboolean starts(const char *t, const char *prefix)
{
    return !g_ascii_strncasecmp(t, prefix, strlen(prefix));
}

static char *query_value(const char *query, const char *key)
{
    char **pairs = g_strsplit(query ? query : "", "&", -1);
    char *r = NULL;
    for (int i = 0; pairs[i] && !r; i++) {
        char *eq = strchr(pairs[i], '=');
        if (eq && (gsize)(eq - pairs[i]) == strlen(key) && !g_ascii_strncasecmp(pairs[i], key, eq - pairs[i]))
            r = g_uri_unescape_string(eq + 1, NULL);
    }
    g_strfreev(pairs);
    return r;
}

static Meaning meaning_of(const char *text)
{
    Meaning m = {"Text", g_ptr_array_new_with_free_func(g_free)};
    const char *t = text;
    while (g_ascii_isspace(*t))
        t++;
    if (starts(t, "WIFI:")) {
        m.kind = "Wi-Fi network";
        mecard_field(&m, t + 5, "S", "Network name");
        char *ty = mecard_get(t + 5, "T");
        field(&m, "Security", ty && *ty ? (!g_ascii_strcasecmp(ty, "nopass") ? "none" : ty) : NULL);
        g_free(ty);
        mecard_field(&m, t + 5, "P", "Password");
        char *hid = mecard_get(t + 5, "H");
        if (hid && !g_ascii_strcasecmp(hid, "true"))
            field(&m, "Hidden", "yes");
        g_free(hid);
    } else if (starts(t, "BEGIN:VCARD")) {
        static const char *const k[] = {"FN", "N", "ORG", "TITLE", "TEL", "EMAIL", "ADR", "URL", "NOTE", NULL};
        static const char *const l[] = {"Name", "Name (parts)", "Organization", "Title", "Phone", "E-mail",
                                        "Address", "Web site", "Note"};
        m.kind = "Contact (vCard)";
        vlines(&m, t, k, l);
        gboolean fn = FALSE;   /* the parts of the name only when there is no full name */
        for (guint i = 0; i + 1 < m.fields->len; i += 2)
            fn |= !strcmp(g_ptr_array_index(m.fields, i), "Name");
        for (guint i = 0; fn && i + 1 < m.fields->len;)
            if (!strcmp(g_ptr_array_index(m.fields, i), "Name (parts)"))
                g_ptr_array_remove_range(m.fields, i, 2);
            else
                i += 2;
    } else if (starts(t, "MECARD:")) {
        m.kind = "Contact";
        mecard_field(&m, t + 7, "N", "Name");
        mecard_field(&m, t + 7, "ORG", "Organization");
        mecard_field(&m, t + 7, "TEL", "Phone");
        mecard_field(&m, t + 7, "EMAIL", "E-mail");
        mecard_field(&m, t + 7, "ADR", "Address");
        mecard_field(&m, t + 7, "URL", "Web site");
        mecard_field(&m, t + 7, "NOTE", "Note");
    } else if (starts(t, "BEGIN:VCALENDAR") || starts(t, "BEGIN:VEVENT")) {
        static const char *const k[] = {"SUMMARY", "DTSTART", "DTEND", "LOCATION", "DESCRIPTION", NULL};
        static const char *const l[] = {"Event", "Starts", "Ends", "Place", "Description"};
        m.kind = "Calendar event";
        vlines(&m, t, k, l);
    } else if (starts(t, "MATMSG:")) {
        m.kind = "E-mail message";
        mecard_field(&m, t + 7, "TO", "To");
        mecard_field(&m, t + 7, "SUB", "Subject");
        mecard_field(&m, t + 7, "BODY", "Message");
    } else if (starts(t, "mailto:")) {
        m.kind = "E-mail address";
        const char *q = strchr(t, '?');
        char *to = g_uri_unescape_segment(t + 7, q, NULL);
        field(&m, "To", to);
        g_free(to);
        char *sub = query_value(q ? q + 1 : NULL, "subject"), *body = query_value(q ? q + 1 : NULL, "body");
        field(&m, "Subject", sub);
        field(&m, "Message", body);
        g_free(sub), g_free(body);
    } else if (starts(t, "tel:")) {
        m.kind = "Phone number";
        field(&m, "Number", t + 4);
    } else if (starts(t, "smsto:") || starts(t, "sms:")) {
        m.kind = "Text message (SMS)";
        const char *b = strchr(t, ':') + 1;
        const char *sep = strpbrk(b, ":?");
        char *num = sep ? g_strndup(b, sep - b) : g_strdup(b);
        field(&m, "Number", num);
        g_free(num);
        if (sep && *sep == ':')
            field(&m, "Message", sep + 1);
        else if (sep) {
            char *body = query_value(sep + 1, "body");
            field(&m, "Message", body);
            g_free(body);
        }
    } else if (starts(t, "geo:")) {
        double la, lo;
        m.kind = "Place";
        if (sscanf(t + 4, "%lf,%lf", &la, &lo) == 2) {
            char *v = g_strdup_printf("%.6f, %.6f", la, lo);
            field(&m, "Latitude, longitude", v);
            g_free(v);
        }
    }
    return m;
}

/* ---------- board ---------- */

typedef struct {
    GtkWidget *win, *area, *view, *status, *copy, *open;
    GtkTextBuffer *buf;
    GdkPixbuf *img;
    cairo_surface_t *surf, *disp;
    double disp_s;
    int iw, ih;
    double x0, y0, x1, y1;   /* rectangle, image coordinates; x1 <= x0 means none */
    double ax, ay, ox0, oy0;
    int drag;                /* 0 none, 1 new, 2 move */
    GPtrArray *codes;
    char *link;              /* the first link found */
} Qr;

static double view_scale(Qr *q)
{
    int aw = gtk_widget_get_allocated_width(q->area), ah = gtk_widget_get_allocated_height(q->area);
    return CLAMP(MIN((aw - 40.0) / q->iw, (ah - 40.0) / q->ih), 0.01, 4.0);
}

static void origin(Qr *q, double *ox, double *oy)
{
    double s = view_scale(q);
    *ox = floor((gtk_widget_get_allocated_width(q->area) - q->iw * s) / 2);
    *oy = floor((gtk_widget_get_allocated_height(q->area) - q->ih * s) / 2);
}

static gboolean has_rect(Qr *q)
{
    return q->x1 - q->x0 >= 1 && q->y1 - q->y0 >= 1;
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, Qr *q)
{
    cairo_set_source_rgb(cr, 0.16, 0.16, 0.17);
    cairo_paint(cr);
    double s = view_scale(q), ox, oy;
    origin(q, &ox, &oy);
    if (!q->disp || fabs(q->disp_s - s) > 1e-9) {
        if (q->disp)
            cairo_surface_destroy(q->disp);
        q->disp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, MAX(1, (int)ceil(q->iw * s)), MAX(1, (int)ceil(q->ih * s)));
        cairo_t *dc = cairo_create(q->disp);
        cairo_scale(dc, s, s);
        cairo_set_source_surface(dc, q->surf, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(dc), CAIRO_FILTER_GOOD);
        cairo_paint(dc);
        cairo_destroy(dc);
        q->disp_s = s;
    }
    cairo_set_source_surface(cr, q->disp, ox, oy);
    cairo_paint(cr);
    if (has_rect(q)) {
        double rx = ox + q->x0 * s, ry = oy + q->y0 * s, rw = (q->x1 - q->x0) * s, rh = (q->y1 - q->y0) * s;
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_rectangle(cr, ox, oy, q->iw * s, q->ih * s);
        cairo_rectangle(cr, rx, ry, rw, rh);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
        cairo_fill(cr);
        cairo_set_line_width(cr, 1);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_rectangle(cr, floor(rx) + 0.5, floor(ry) + 0.5, floor(rw), floor(rh));
        cairo_stroke(cr);
    }
    cairo_set_line_width(cr, 3);
    cairo_set_source_rgb(cr, 0.2, 0.9, 0.3);
    for (guint i = 0; q->codes && i < q->codes->len; i++) {
        QrCode *c = g_ptr_array_index(q->codes, i);
        for (int k = 0; k < c->n; k++)
            (k ? cairo_line_to : cairo_move_to)(cr, ox + c->x[k] * s, oy + c->y[k] * s);
        if (c->n)
            cairo_close_path(cr);
        cairo_stroke(cr);
    }
    return TRUE;
}

static void add_text(Qr *q, const char *text, const char *tag)
{
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(q->buf, &end);
    gtk_text_buffer_insert_with_tags_by_name(q->buf, &end, text, -1, tag, NULL);
}

static void ask_open(Qr *q);

static void show_results(Qr *q)
{
    gtk_text_buffer_set_text(q->buf, "", -1);
    g_clear_pointer(&q->link, g_free);
    for (guint i = 0; i < q->codes->len; i++) {
        QrCode *c = g_ptr_array_index(q->codes, i);
        char *link = link_of(c->text);
        Meaning m = link ? (Meaning){"Link", g_ptr_array_new_with_free_func(g_free)} : meaning_of(c->text);
        char *head = q->codes->len > 1 ? g_strdup_printf("QR code %u of %u: %s\n", i + 1, q->codes->len, m.kind)
                                       : g_strdup_printf("%s\n", m.kind);
        add_text(q, head, "head");
        g_free(head);
        if (link) {
            char *host = link_host(link);
            if (host) {
                add_text(q, "Web site\n", "label");
                add_text(q, host, "value");
                add_text(q, "\n", NULL);
            }
            g_free(host);
            add_text(q, "Address\n", "label");
            add_text(q, link, "value");
            add_text(q, "\n", NULL);
            if (!q->link)
                q->link = g_strdup(link);
        }
        for (guint f = 0; f + 1 < m.fields->len; f += 2) {
            add_text(q, g_ptr_array_index(m.fields, f), "label");
            add_text(q, "\n", "label");
            add_text(q, g_ptr_array_index(m.fields, f + 1), "value");
            add_text(q, "\n", NULL);
        }
        if (!link) {
            add_text(q, m.fields->len ? "Content as read\n" : "Content\n", "label");
            add_text(q, c->text, "value");
            add_text(q, "\n", NULL);
        }
        add_text(q, "\n", NULL);
        g_ptr_array_unref(m.fields);
        g_free(link);
    }
    gtk_widget_set_sensitive(q->copy, q->codes->len > 0);
    gtk_widget_set_sensitive(q->open, q->link != NULL);
    char *st = !q->codes->len ? g_strdup("No QR code found in the rectangle. Draw it a little larger than the code, "
                                         "with some white margin.")
                              : g_strdup_printf("%u QR code%s found.", q->codes->len, q->codes->len > 1 ? "s" : "");
    gtk_label_set_text(GTK_LABEL(q->status), st);
    g_free(st);
    gtk_widget_queue_draw(q->area);
}

static void scan(Qr *q)
{
    if (!qr_available())
        return;
    if (q->codes)
        g_ptr_array_unref(q->codes);
    int x = 0, y = 0, w = q->iw, h = q->ih;
    if (has_rect(q))
        x = (int)q->x0, y = (int)q->y0, w = (int)(q->x1 - q->x0), h = (int)(q->y1 - q->y0);
    q->codes = qr_scan(q->img, x, y, w, h);
    show_results(q);
    if (q->link)
        ask_open(q);
}

/* Shows the link and opens it in the web browser only if the user says so. */
static void ask_open(Qr *q)
{
    if (!q->link)
        return;
    char *host = link_host(q->link);
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(q->win), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                          "The QR code contains a link. Open it?");
    gtk_window_set_title(GTK_WINDOW(d), "Open Link?");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
        "Web site: %s\n\n%s\n\nOpen it only if you trust where the QR code comes from.", host ? host : "(unknown)", q->link);
    GtkWidget *area = gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(d));
    GList *kids = gtk_container_get_children(GTK_CONTAINER(area));
    for (GList *l = kids; l; l = l->next)
        if (GTK_IS_LABEL(l->data))
            gtk_label_set_selectable(GTK_LABEL(l->data), TRUE);
    g_list_free(kids);
    gtk_dialog_add_buttons(GTK_DIALOG(d), "_Cancel", GTK_RESPONSE_CANCEL, "_Open Link", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
    int r = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    g_free(host);
    if (r == GTK_RESPONSE_ACCEPT) {
        GError *e = NULL;
        if (!gtk_show_uri_on_window(GTK_WINDOW(q->win), q->link, GDK_CURRENT_TIME, &e)) {
            msg(GTK_WINDOW(q->win), GTK_MESSAGE_ERROR, "Could not open the link:\n%s", e->message);
            g_error_free(e);
        }
    }
}

static void on_open(GtkButton *b, Qr *q)
{
    ask_open(q);
}

static void on_copy(GtkButton *b, Qr *q)
{
    GString *s = g_string_new(NULL);
    for (guint i = 0; i < q->codes->len; i++)
        g_string_append_printf(s, "%s%s", i ? "\n" : "", ((QrCode *)g_ptr_array_index(q->codes, i))->text);
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), s->str, -1);
    gtk_label_set_text(GTK_LABEL(q->status), "Copied to the clipboard.");
    g_string_free(s, TRUE);
}

static void on_whole(GtkButton *b, Qr *q)
{
    q->x0 = q->y0 = 0, q->x1 = q->iw, q->y1 = q->ih;
    scan(q);
}

static void on_scan(GtkButton *b, Qr *q)
{
    scan(q);
}

static void to_image(Qr *q, double wx, double wy, double *x, double *y)
{
    double s = view_scale(q), ox, oy;
    origin(q, &ox, &oy);
    *x = CLAMP((wx - ox) / s, 0, q->iw);
    *y = CLAMP((wy - oy) / s, 0, q->ih);
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Qr *q)
{
    if (e->button != 1 || e->type != GDK_BUTTON_PRESS)
        return TRUE;
    to_image(q, e->x, e->y, &q->ax, &q->ay);
    gboolean inside = has_rect(q) && q->ax > q->x0 && q->ax < q->x1 && q->ay > q->y0 && q->ay < q->y1;
    q->drag = inside ? 2 : 1;
    q->ox0 = q->x0, q->oy0 = q->y0;
    return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Qr *q)
{
    double x, y;
    to_image(q, e->x, e->y, &x, &y);
    if (!q->drag) {
        gboolean inside = has_rect(q) && x > q->x0 && x < q->x1 && y > q->y0 && y < q->y1;
        GdkCursor *c = gdk_cursor_new_from_name(gtk_widget_get_display(w), inside ? "move" : "crosshair");
        gdk_window_set_cursor(gtk_widget_get_window(w), c);
        if (c)
            g_object_unref(c);
        return TRUE;
    }
    if (q->drag == 1) {
        q->x0 = round(MIN(q->ax, x)), q->x1 = round(MAX(q->ax, x));
        q->y0 = round(MIN(q->ay, y)), q->y1 = round(MAX(q->ay, y));
    } else {
        double rw = q->x1 - q->x0, rh = q->y1 - q->y0;
        q->x0 = round(CLAMP(q->ox0 + x - q->ax, 0, q->iw - rw)), q->x1 = q->x0 + rw;
        q->y0 = round(CLAMP(q->oy0 + y - q->ay, 0, q->ih - rh)), q->y1 = q->y0 + rh;
    }
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, Qr *q)
{
    if (e->button != 1 || !q->drag)
        return TRUE;
    gboolean moved = q->drag == 2 ? (q->x0 != q->ox0 || q->y0 != q->oy0) : TRUE;
    q->drag = 0;
    if (q->x1 - q->x0 < 8 || q->y1 - q->y0 < 8) {   /* a click: no rectangle */
        q->x0 = q->y0 = q->x1 = q->y1 = 0;
        gtk_widget_queue_draw(w);
        return TRUE;
    }
    if (moved)
        scan(q);
    return TRUE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Qr *q)
{
    if (e->keyval == GDK_KEY_Escape) {
        gtk_widget_destroy(q->win);
        return TRUE;
    }
    return FALSE;
}

static void on_close(GtkButton *b, Qr *q)
{
    gtk_widget_destroy(q->win);
}

static void on_destroy(GtkWidget *w, Qr *q)
{
    g_object_unref(q->img);
    cairo_surface_destroy(q->surf);
    if (q->disp)
        cairo_surface_destroy(q->disp);
    if (q->codes)
        g_ptr_array_unref(q->codes);
    g_free(q->link);
    g_free(q);
}

void qr_board_open(GtkWindow *parent, GdkPixbuf *img, const int *init_rect)
{
    Qr *q = g_new0(Qr, 1);
    q->img = g_object_ref(img);
    q->iw = gdk_pixbuf_get_width(img);
    q->ih = gdk_pixbuf_get_height(img);
    q->surf = pixbuf_to_surface(img);

    q->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(q->win), "QR Code Board – " APP_NAME);
    gtk_window_set_transient_for(GTK_WINDOW(q->win), parent);
    gtk_window_set_modal(GTK_WINDOW(q->win), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(q->win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(q->win), 1200, 800);

    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(top), 6);
    GtkWidget *hint = gtk_label_new("Drag a rectangle around the QR code: it is read when you release the button.");
    gtk_label_set_xalign(GTK_LABEL(hint), 0);
    gtk_box_pack_start(GTK_BOX(top), hint, TRUE, TRUE, 0);
    GtkWidget *whole = gtk_button_new_with_mnemonic("_Whole Image");
    gtk_widget_set_tooltip_text(whole, "Look for QR codes in the whole image");
    GtkWidget *again = gtk_button_new_with_mnemonic("_Read Again");
    gtk_widget_set_tooltip_text(again, "Read the rectangle again");
    gtk_box_pack_start(GTK_BOX(top), whole, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top), again, FALSE, FALSE, 0);

    q->area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(q->area, TRUE);
    gtk_widget_set_vexpand(q->area, TRUE);
    gtk_widget_add_events(q->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);

    GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(side), 6);
    gtk_widget_set_size_request(side, 360, -1);
    q->view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(q->view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(q->view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(q->view), 8);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(q->view), 8);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(q->view), 8);
    q->buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(q->view));
    gtk_text_buffer_create_tag(q->buf, "head", "weight", PANGO_WEIGHT_BOLD, "scale", 1.15, "pixels-below-lines", 6, NULL);
    gtk_text_buffer_create_tag(q->buf, "label", "foreground", "#9a9a9a", "scale", 0.9, NULL);
    gtk_text_buffer_create_tag(q->buf, "value", "pixels-below-lines", 6, NULL);
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(sw), q->view);
    gtk_box_pack_start(GTK_BOX(side), sw, TRUE, TRUE, 0);
    GtkWidget *btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    q->copy = gtk_button_new_with_mnemonic("_Copy Text");
    q->open = gtk_button_new_with_mnemonic("_Open Link…");
    gtk_widget_set_tooltip_text(q->open, "Asks first, then opens the link in the web browser");
    gtk_widget_set_sensitive(q->copy, FALSE);
    gtk_widget_set_sensitive(q->open, FALSE);
    gtk_box_pack_start(GTK_BOX(btns), q->copy, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(btns), q->open, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(side), btns, FALSE, FALSE, 0);

    GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(mid), q->area, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(mid), side, FALSE, FALSE, 0);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(bar), 6);
    q->status = gtk_label_new(qr_available() ? "Draw a rectangle around a QR code."
                                             : "QR codes are read with the zbar library, which is not installed "
                                               "(Debian, Ubuntu, Mint: package libzbar0).");
    gtk_label_set_xalign(GTK_LABEL(q->status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(q->status), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(bar), q->status, TRUE, TRUE, 0);
    GtkWidget *close = gtk_button_new_with_mnemonic("C_lose");
    gtk_box_pack_start(GTK_BOX(bar), close, FALSE, FALSE, 0);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(box), top, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), mid, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(q->win), box);
    gtk_widget_set_sensitive(whole, qr_available());
    gtk_widget_set_sensitive(again, qr_available());

    g_signal_connect(q->area, "draw", G_CALLBACK(on_draw), q);
    g_signal_connect(q->area, "button-press-event", G_CALLBACK(on_press), q);
    g_signal_connect(q->area, "motion-notify-event", G_CALLBACK(on_motion), q);
    g_signal_connect(q->area, "button-release-event", G_CALLBACK(on_release), q);
    g_signal_connect(whole, "clicked", G_CALLBACK(on_whole), q);
    g_signal_connect(again, "clicked", G_CALLBACK(on_scan), q);
    g_signal_connect(q->copy, "clicked", G_CALLBACK(on_copy), q);
    g_signal_connect(q->open, "clicked", G_CALLBACK(on_open), q);
    g_signal_connect(close, "clicked", G_CALLBACK(on_close), q);
    g_signal_connect(q->win, "key-press-event", G_CALLBACK(on_key), q);
    g_signal_connect(q->win, "destroy", G_CALLBACK(on_destroy), q);
    gtk_widget_show_all(q->win);
    gtk_widget_grab_focus(q->area);

    if (init_rect && init_rect[2] >= 8 && init_rect[3] >= 8) {   /* the viewer's Shift+drag selection */
        q->x0 = init_rect[0], q->y0 = init_rect[1], q->x1 = init_rect[0] + init_rect[2], q->y1 = init_rect[1] + init_rect[3];
        scan(q);
    }
}
