/* windows.c - checks what is specific to Windows, without a window: names outside the system
 * code page, every output format, EXIF and color profiles, files in use, the Recycle Bin.
 * Usage: make check   (or build/check.exe <video> to try a video thumbnail too) */
#include "common.h"
#include <string.h>
#include <glib/gstdio.h>

static int bad;
static GError *e;

static void check(const char *name, gboolean ok, const char *detail)
{
    if (!detail && e)
        detail = e->message;
    g_print("%s %s%s%s\n", ok ? "PASS" : "FAIL", name, detail ? ": " : "", detail ? detail : "");
    bad += !ok;
    g_clear_error(&e);
}

static double mean_diff(GdkPixbuf *a, GdkPixbuf *b)
{
    int w = gdk_pixbuf_get_width(a), h = gdk_pixbuf_get_height(a);
    if (w != gdk_pixbuf_get_width(b) || h != gdk_pixbuf_get_height(b))
        return 999;
    double s = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 3; c++)
                s += ABS(gdk_pixbuf_get_pixels(a)[y * gdk_pixbuf_get_rowstride(a) + x * gdk_pixbuf_get_n_channels(a) + c] -
                         gdk_pixbuf_get_pixels(b)[y * gdk_pixbuf_get_rowstride(b) + x * gdk_pixbuf_get_n_channels(b) + c]);
    return s / (3.0 * w * h);
}

static gpointer hold_open(gpointer path)
{
    FILE *f = g_fopen(path, "rb");   /* like a thumbnail being made: blocks a replacement */
    g_usleep(300000);
    if (f)
        fclose(f);
    return NULL;
}

int main(int argc, char **argv)
{
    formats_init();
    settings_load();
    char *dir = g_dir_make_tmp("andview-XXXXXX", NULL), *sub = g_build_filename(dir, "Foto è 日本 Ελ", NULL);
    g_mkdir(sub, 0755);
    char *d;

    GdkPixbuf *img = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 200, 120);
    for (int y = 0; y < 120; y++)
        for (int x = 0; x < 200; x++) {
            guchar *p = gdk_pixbuf_get_pixels(img) + y * gdk_pixbuf_get_rowstride(img) + x * 3;
            p[0] = 40 + x / 2, p[1] = 60 + y, p[2] = 200 - x / 2;
        }

    check("LittleCMS found", cms_available(), NULL);
    for (int i = 0; i < n_save_formats; i++)
        for (int space = OUT_SRGB; space < OUT_COUNT; space++) {
            SaveOpts o;
            save_opts_defaults(&o);
            o.quality = 98, o.subsampling = 0, o.webp_quality = 98;
            o.out_space = space;
            char *n = g_strdup_printf("immagine ñ 写真 %s.%s", out_space_name(space), save_formats[i].ext);
            char *p = g_build_filename(sub, n, NULL), *t = g_strdup_printf("%s, %s", save_formats[i].label, out_space_name(space));
            gboolean ok = save_pixbuf_opts(img, p, NULL, &o, NULL, &e);
            GdkPixbuf *back = ok ? load_image(p, &e) : NULL;
            double diff = back ? mean_diff(img, back) : 999;
            d = e ? g_strdup(e->message) : g_strdup_printf("mean difference %.2f", diff);
            check(t, diff < 3, d);
            gsize len;
            guchar *icc = icc_from_file(p, &len);
            if (i < 4)   /* the formats that carry a profile */
                check("  profile inside", icc && (space == OUT_SRGB) == icc_is_srgb(icc, len), NULL);
            g_free(icc);
            g_clear_error(&e);
            g_clear_object(&back);
            g_free(d), g_free(t), g_free(p), g_free(n);
        }
    check("zbar found", qr_available(), NULL);
    check("AVIF loader", is_image_file("a.avif"), NULL);
    check("SVG loader", is_image_file("a.svg"), NULL);

    char *jpg = g_build_filename(sub, "scatto 東京.jpg", NULL), *cut = g_build_filename(sub, "ritaglio 東京.jpg", NULL);
    check("JPEG saved", save_pixbuf(img, jpg, 90, NULL, &e), NULL);
    struct _ExifData *ed = exif_from_file(jpg);
    check("EXIF read and written under a Unicode name", ed != NULL, NULL);
    check("lossless crop", jpeg_lossless_crop(jpg, cut, 16, 16, 64, 48, &e), NULL);
    int w = 0, h = 0, mw, mh;
    check("  its size", jpeg_crop_info(cut, &w, &h, &mw, &mh) && w == 64 && h == 48, NULL);

    GdkPixbuf *part = gdk_pixbuf_new_subpixbuf(img, 16, 16, 64, 48), *got = load_image(cut, NULL);
    check("  its pixels", got && mean_diff(part, got) < 3, NULL);
    for (int q = 40; q <= 100; q += 30) {   /* a JPEG keeps its own quality */
        char *qp = g_strdup_printf("%s\\qualità %d.jpg", sub, q), *t = g_strdup_printf("JPEG quality %d read back", q);
        save_pixbuf(img, qp, q, NULL, NULL);
        d = g_strdup_printf("%d", jpeg_file_quality(qp));
        check(t, jpeg_quality_for(qp) == q, d);
        g_free(d), g_free(t), g_free(qp);
    }
    char *qpng = g_build_filename(sub, "qualità.png", NULL);
    check("a PNG uses the quality preference", save_pixbuf(img, qpng, 90, NULL, NULL) && jpeg_file_quality(qpng) == 0 &&
          jpeg_quality_for(qpng) == settings.jpeg_quality, NULL);
    g_free(qpng);
    g_object_unref(part);
    g_clear_object(&got);

    char *broken = g_build_filename(sub, "rotto.jpg", NULL), *bpng = g_build_filename(sub, "rotto.png", NULL);
    g_file_set_contents(broken, "\xFF\xD8\xFF\xE0 not a picture", 18, NULL);
    g_file_set_contents(bpng, "\x89PNG\r\n\x1a\n\0\0\0\rIHDR broken", 28, NULL);
    check("broken JPEG refused", !jpeg_crop_info(broken, &w, &h, &mw, &mh) && !jpeg_lossless_crop(broken, cut, 0, 0, 8, 8, NULL), NULL);
    check("broken PNG refused", !load_image(bpng, NULL), NULL);

    GThread *t = g_thread_new("reader", hold_open, jpg);
    g_usleep(50000);
    check("saving over a file that is being read", save_pixbuf(img, jpg, 90, jpg, &e), NULL);
    g_clear_error(&e);
    g_thread_join(t);

    check("same path in another case", path_same("C:\\Foto\\È.JPG", "c:\\foto\\è.jpg") && !path_same("C:\\a", "C:\\b"), NULL);
    check("names in the order of File Explorer", name_order("a foto 東.jpg", "B.png") < 0 &&
          name_order("IMG_9.jpg", "img_10.jpg") < 0 && name_order("è.jpg", "f.jpg") < 0, NULL);
    check("extension", !path_dot("C:\\a.b\\file") && !strcmp(path_dot("C:\\a.b\\f.png"), ".png"), NULL);
    d = path_absolute("c:/windows/../Windows");
    check("absolute path", !strcmp(d, "C:\\Windows"), d);
    g_free(d);
    char name[] = "12:30 a/b?.x";
    clean_file_name(name);
    check("forbidden characters", !strcmp(name, "12-30 a-b-.x"), name);
    char *ads = g_build_filename(sub, "a:b.jpg", NULL);
    check("no save into a hidden stream", !save_pixbuf(img, ads, 90, NULL, NULL), NULL);

    check("Recycle Bin", trash_path(cut, &e) && !g_file_test(cut, G_FILE_TEST_EXISTS), NULL);
    g_clear_error(&e);
    /* the same file through the network name of the disk: there is no Recycle Bin there */
    char *unc = g_strdup_printf("\\\\localhost\\%c$%s", jpg[0], jpg + 2);
    if (g_file_test(unc, G_FILE_TEST_EXISTS)) {
        gboolean r = trash_path(unc, &e);
        check("without a Recycle Bin the file is kept", !r && g_error_matches(e, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED) &&
              g_file_test(jpg, G_FILE_TEST_EXISTS), NULL);
        g_clear_error(&e);
    } else {
        g_print("SKIP without a Recycle Bin: no administrative share\n");
    }

    if (argc > 1) {
        GdkPixbuf *v = video_thumbnail(argv[1], 256);
        d = v ? g_strdup_printf("%d x %d", gdk_pixbuf_get_width(v), gdk_pixbuf_get_height(v)) : NULL;
        check("video thumbnail", v != NULL, d);
        g_free(d);
    }

    GDir *gd = g_dir_open(sub, 0, NULL);
    const char *n;
    int left = 0;
    while (gd && (n = g_dir_read_name(gd))) {
        left += g_str_has_suffix(n, ".avtmp") || g_str_has_suffix(n, ".avcrop");
        char *p = g_build_filename(sub, n, NULL);
        g_unlink(p);
        g_free(p);
    }
    if (gd)
        g_dir_close(gd);
    check("no temporary files left", left == 0, NULL);
    g_rmdir(sub);
    g_rmdir(dir);
    g_print(bad ? "%d FAILED\n" : "all passed\n", bad);
    return bad != 0;
}
