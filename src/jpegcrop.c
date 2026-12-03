/* jpegcrop.c - lossless JPEG cropping: DCT coefficient blocks are copied, never
 * decoded and re-encoded, so the cropped area is bit-identical to the original. */
#include "common.h"
#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include <jpeglib.h>
#include <glib/gstdio.h>

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jump;
    char msg[JMSG_LENGTH_MAX];
} ErrMgr;

static void on_error(j_common_ptr c)
{
    ErrMgr *e = (ErrMgr *)c->err;
    c->err->format_message(c, e->msg);
    longjmp(e->jump, 1);
}

gboolean jpeg_crop_info(const char *path, int *w, int *h, int *mcu_w, int *mcu_h)
{
    FILE *f = g_fopen(path, "rb");
    if (!f)
        return FALSE;
    struct jpeg_decompress_struct src;
    ErrMgr err;
    src.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = on_error;
    if (setjmp(err.jump)) {
        jpeg_destroy_decompress(&src);
        fclose(f);
        return FALSE;
    }
    jpeg_create_decompress(&src);
    jpeg_stdio_src(&src, f);
    jpeg_read_header(&src, TRUE);
    *w = src.image_width;
    *h = src.image_height;
    /* a single-component (grayscale) image is not interleaved: its unit is one 8x8 block */
    *mcu_w = src.num_components == 1 ? DCTSIZE : src.max_h_samp_factor * DCTSIZE;
    *mcu_h = src.num_components == 1 ? DCTSIZE : src.max_v_samp_factor * DCTSIZE;
    jpeg_destroy_decompress(&src);
    fclose(f);
    return TRUE;
}

/* Crops the JPEG at src (file pixel coordinates, before any EXIF rotation) into dst.
 * x and y are moved down to the nearest block boundary and w, h grow to compensate,
 * so the result always contains the requested area. All APPn/COM markers are kept. */
gboolean jpeg_lossless_crop(const char *src_path, const char *dst_path, int px, int py, int pw, int ph, GError **err)
{
    /* changed after setjmp, so they must survive a longjmp from the error handler */
    volatile int x = px, y = py, w = pw, h = ph;
    FILE *fin = g_fopen(src_path, "rb");
    if (!fin) {
        g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno), "Cannot open %s", src_path);
        return FALSE;
    }
    char *tmp = g_strconcat(dst_path, ".avcrop", NULL);
    FILE *fout = g_fopen(tmp, "wb");
    if (!fout) {
        g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno), "Cannot write %s", tmp);
        fclose(fin);
        g_free(tmp);
        return FALSE;
    }

    struct jpeg_decompress_struct src;
    struct jpeg_compress_struct dst;
    ErrMgr e1, e2;
    src.err = jpeg_std_error(&e1.pub);
    dst.err = jpeg_std_error(&e2.pub);
    e1.pub.error_exit = e2.pub.error_exit = on_error;
    volatile gboolean ok = FALSE;
    e1.msg[0] = e2.msg[0] = 0;
    jpeg_create_decompress(&src);
    jpeg_create_compress(&dst);
    if (setjmp(e1.jump) || setjmp(e2.jump)) {
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_FAILED, "JPEG error: %s", *e1.msg ? e1.msg : e2.msg);
        goto out;
    }

    jpeg_stdio_src(&src, fin);
    jpeg_save_markers(&src, JPEG_COM, 0xFFFF);
    for (int m = 0; m < 16; m++)
        jpeg_save_markers(&src, JPEG_APP0 + m, 0xFFFF);
    jpeg_read_header(&src, TRUE);

    int iw = src.image_width, ih = src.image_height;
    int mw = src.num_components == 1 ? DCTSIZE : src.max_h_samp_factor * DCTSIZE;
    int mh = src.num_components == 1 ? DCTSIZE : src.max_v_samp_factor * DCTSIZE;
    x = CLAMP(x, 0, iw - 1);
    y = CLAMP(y, 0, ih - 1);
    int ax = x / mw * mw, ay = y / mh * mh;
    w = CLAMP(w + (x - ax), 1, iw - ax);
    h = CLAMP(h + (y - ay), 1, ih - ay);
    int xi = ax / mw, yi = ay / mh;                     /* crop offset in iMCUs */
    int wi = (w + mw - 1) / mw, hi = (h + mh - 1) / mh;  /* crop size in iMCUs */

    /* destination arrays must be requested before the source is read */
    jvirt_barray_ptr dcoef[MAX_COMPONENTS];
    for (int ci = 0; ci < src.num_components; ci++) {
        jpeg_component_info *c = src.comp_info + ci;
        int hs = src.num_components == 1 ? 1 : c->h_samp_factor, vs = src.num_components == 1 ? 1 : c->v_samp_factor;
        dcoef[ci] = (*src.mem->request_virt_barray)((j_common_ptr)&src, JPOOL_IMAGE, TRUE,
                                                    (JDIMENSION)(wi * hs), (JDIMENSION)(hi * vs), (JDIMENSION)vs);
    }
    jvirt_barray_ptr *scoef = jpeg_read_coefficients(&src);

    for (int ci = 0; ci < src.num_components; ci++) {
        jpeg_component_info *c = src.comp_info + ci;
        int hs = src.num_components == 1 ? 1 : c->h_samp_factor, vs = src.num_components == 1 ? 1 : c->v_samp_factor;
        int xb = xi * hs, yb = yi * vs;
        int src_wb = c->width_in_blocks, src_hb = c->height_in_blocks;
        int wb = wi * hs, hb = hi * vs;
        for (int by = 0; by < hb; by += vs) {
            JBLOCKARRAY d = (*src.mem->access_virt_barray)((j_common_ptr)&src, dcoef[ci], by, vs, TRUE);
            int sy = MIN(yb + by, src_hb - 1);
            JBLOCKARRAY s = (*src.mem->access_virt_barray)((j_common_ptr)&src, scoef[ci], sy / vs * vs, vs, FALSE);
            for (int r = 0; r < vs; r++) {
                int n = MAX(0, MIN(wb, src_wb - xb));
                memcpy(d[r], s[r] + xb, (size_t)n * sizeof(JBLOCK));
                if (n < wb)   /* padding blocks past the source edge (never visible) */
                    memset(d[r] + n, 0, (size_t)(wb - n) * sizeof(JBLOCK));
            }
        }
    }

    jpeg_copy_critical_parameters(&src, &dst);
    dst.image_width = w;
    dst.image_height = h;
#if JPEG_LIB_VERSION >= 70   /* the libjpeg of MSYS2: the size written comes from these */
    dst.jpeg_width = w;
    dst.jpeg_height = h;
#endif
    dst.optimize_coding = TRUE;
    jpeg_stdio_dest(&dst, fout);
    jpeg_write_coefficients(&dst, dcoef);
    for (jpeg_saved_marker_ptr m = src.marker_list; m; m = m->next) {
        /* the library writes its own JFIF and Adobe headers */
        if (dst.write_JFIF_header && m->marker == JPEG_APP0 && m->data_length >= 5 && !memcmp(m->data, "JFIF", 5))
            continue;
        if (dst.write_Adobe_marker && m->marker == JPEG_APP0 + 14 && m->data_length >= 5 &&
            !memcmp(m->data, "Adobe", 5))
            continue;
        jpeg_write_marker(&dst, m->marker, m->data, m->data_length);
    }
    jpeg_finish_compress(&dst);
    jpeg_finish_decompress(&src);
    ok = TRUE;

out:
    jpeg_destroy_compress(&dst);
    jpeg_destroy_decompress(&src);
    fclose(fin);
    if (fclose(fout) != 0 && ok) {
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_IO, "Write error on %s", tmp);
        ok = FALSE;
    }
    if (ok && !file_replace(tmp, dst_path)) {
        g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno), "Cannot write %s", dst_path);
        ok = FALSE;
    }
    if (!ok)
        g_unlink(tmp);
    g_free(tmp);
    if (ok && !meta_update_dims(dst_path, w, h))   /* no EXIF to update: just record the software */
        meta_set_software(dst_path);
    return ok;
}
