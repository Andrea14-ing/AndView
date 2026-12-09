/* common.h - shared declarations for AndView */
#ifndef ANDVIEW_COMMON_H
#define ANDVIEW_COMMON_H

#include <gtk/gtk.h>

#define APP_NAME "AndView"
#define APP_ID "andview"
#define APP_VERSION "1.6"
#define APP_ICON_RESOURCE "/org/andview/andview.png"   /* embedded, see data/andview.gresource.xml */
#define APP_SOFTWARE APP_NAME " " APP_VERSION   /* written as the processing software */

typedef struct Browser Browser;

/* saveopts.c: output formats and their encoder settings. JPEG quality lives in
 * settings.jpeg_quality so the existing preference keeps working. */
typedef struct {
    int quality;        /* JPEG 1..100 */
    int subsampling;    /* JPEG chroma: 0 = 4:4:4, 1 = 4:2:2, 2 = 4:2:0 */
    int progressive;   /* JPEG coding is always optimized */
    int png_level;      /* 0..9 */
    int tiff_comp;      /* index into the TIFF compression list */
    int webp_quality;
    int webp_preset;
    int out_space;      /* OUT_*: the color space of the file; not remembered, every save starts at Original */
} SaveOpts;

enum { OUT_ORIGINAL, OUT_SRGB, OUT_P3, OUT_ADOBE, OUT_PROPHOTO, OUT_REC2020, OUT_COUNT };
const char *out_space_name(int i);

typedef struct { const char *label, *type, *ext; } SaveFormat;
extern const SaveFormat save_formats[];
extern const int n_save_formats;

void save_opts_defaults(SaveOpts *o);
void save_opts_current(SaveOpts *o);            /* the saved preferences */
void save_opts_remember(const SaveOpts *o);     /* store as preferences (and save settings) */
const char *save_type_for_path(const char *path);
const SaveFormat *save_format_for_type(const char *type);
/* Writes through a temporary file; type NULL = from the extension, o NULL = preferences. */
/* pb is in the sRGB working space; the file gets profile_from's RGB profile (pixels converted
 * to it) or sRGB, embedded in JPEG, PNG, TIFF and WebP */
gboolean save_pixbuf_opts(GdkPixbuf *pb, const char *path, const char *type, const SaveOpts *o,
                          const char *profile_from, GError **err);
/* Format chooser plus per-format options; "changed" callback when the format changes. */
GtkWidget *save_opts_widget(const char *type, GCallback on_format, gpointer data);
const SaveFormat *save_opts_widget_format(GtkWidget *w);
void save_opts_widget_get(GtkWidget *w, SaveOpts *o);
void save_opts_widget_set_quality(GtkWidget *w, int quality, const char *note);   /* JPEG slider */
int jpeg_file_quality(const char *path);   /* estimated from the file's tables, 0 if not a JPEG */
int jpeg_quality_for(const char *src);     /* the source's quality if it is a JPEG, else the preference */
char *save_path_with_ext(const char *path, const SaveFormat *f);   /* swaps a known image extension */

/* win32.c: everything that talks to Windows directly */
int name_order(const char *a, const char *b);       /* as File Explorer sorts */
gboolean path_same(const char *a, const char *b);   /* ignores case, as Windows does */
const char *path_dot(const char *path);             /* the dot of the extension, or NULL */
char *path_absolute(const char *path);
gboolean file_hidden(const char *path);
void clean_file_name(char *name);                   /* '-' for what Windows does not allow */
gboolean file_name_valid(const char *name);
gboolean file_replace(const char *tmp, const char *path);   /* moves tmp over path */
gboolean open_with_system(const char *target);      /* a file or a web address */
GdkPixbuf *shell_thumbnail(const char *path, int size);   /* NULL if none; thread-safe */
gboolean trash_path(const char *path, GError **err);
void drives_foreach(void (*add)(const char *name, const char *path, gpointer data), gpointer data);
void setup_appearance(void);
gboolean instance_hand_over(const char *path);      /* TRUE: a running AndView opens it */
void instance_listen(Browser *b);
void *lib_open(const char *name);
void *lib_symbol(void *lib, const char *name);

/* util.c: settings, formats, load/save, dialogs */
typedef struct {
    char *last_dir;
    int thumb_size;
    int slide_interval;   /* seconds */
    int jpeg_quality;     /* for sources that are not JPEG: a JPEG keeps its own quality */
    gboolean batch_keep_quality;   /* Batch Convert: JPEG sources keep their own quality */
    int preload;          /* images decoded ahead in the viewer */
    int cache_mb;         /* memory budget of the viewer image cache */
    SaveOpts save;        /* encoder options except JPEG quality */
    int msr_mode, msr_preset, msr_unit;   /* measure board: scale mode, sensor preset, unit */
    double msr_sensor_w, msr_sensor_h, msr_pitch, msr_mag;   /* mm, mm, µm, × */
} Settings;

extern Settings settings;

void settings_load(void);
void settings_save(void);
void formats_init(void);
gboolean is_image_file(const char *name);
gboolean is_video_file(const char *name);
void play_external(GtkWindow *parent, const char *path);   /* in the default video player */
GdkPixbuf *video_thumbnail(const char *path, int size);     /* NULL if none; thread-safe */
void draw_play_sign(cairo_t *cr, double cx, double cy, double r);
GdkPixbuf *add_play_badge(GdkPixbuf *pb);
gboolean format_writable(const char *type);
GdkPixbuf *load_image(const char *path, GError **err);
gboolean save_pixbuf(GdkPixbuf *pb, const char *path, int quality, const char *profile_from, GError **err);   /* preferences, given JPEG quality */
cairo_surface_t *pixbuf_to_surface(GdkPixbuf *pb);
int dialog_run(GtkDialog *d);   /* like gtk_dialog_run, but not modal: the parent is not dimmed */
void about_dialog(GtkWindow *parent);
void msg(GtkWindow *parent, GtkMessageType type, const char *fmt, ...) G_GNUC_PRINTF(3, 4);
gboolean confirm(GtkWindow *parent, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
gboolean trash_file(GtkWindow *parent, const char *path, int *allow_delete, GError **err);

/* imageops.c: pixel operations (in place unless they return a pixbuf) */
void img_apply_lut(GdkPixbuf *pb, guchar lut[3][256]);
void img_lighting(GdkPixbuf *pb, double bright, double contrast, double gamma);
void img_color(GdkPixbuf *pb, double sat, double hue, double dr, double dg, double db);
void img_grayscale(GdkPixbuf *pb);
void img_sepia(GdkPixbuf *pb);
void img_negative(GdkPixbuf *pb);
void img_channel(GdkPixbuf *pb, int channel, gboolean gray);   /* 1 R, 2 G, 3 B */
enum { EDGE_NONE, EDGE_SOBEL, EDGE_PREWITT, EDGE_SCHARR, EDGE_ROBERTS, EDGE_LAPLACIAN, EDGE_CANNY, EDGE_DOG, EDGE_COUNT };
extern const char *edge_names[EDGE_COUNT];
GdkPixbuf *img_edges(GdkPixbuf *src, int method, double sigma, double gain, double threshold);
void img_auto_levels(GdkPixbuf *pb);
void img_vignette(GdkPixbuf *pb, double amount, double size);
void img_redeye(GdkPixbuf *pb, int x, int y, int w, int h);
GdkPixbuf *img_blur(GdkPixbuf *src, double radius);
GdkPixbuf *img_unsharp(GdkPixbuf *src, double amount, double radius, int threshold);
GdkPixbuf *img_sharpen_local(GdkPixbuf *src, double amount, double radius);   /* no halos, converges */
GdkPixbuf *img_denoise(GdkPixbuf *src, double radius, double threshold);
GdkPixbuf *img_nlmeans(GdkPixbuf *src, double sigma, int radius, double detail);   /* noise reduction */
void img_grain(GdkPixbuf *pb, int ox, int oy, double size, double amount, double rough, gboolean mono);
typedef struct {
    double shadows, shadow_range;         /* amount -100..100; effect fades out at this level (0..255) */
    double highlights, highlight_range;   /* amount -100..100; effect starts at this level (0..255) */
    double radius, contrast, saturation;  /* px; -100..100; -100..100 */
} ShadowsHL;
GdkPixbuf *img_shadows_highlights(GdkPixbuf *src, const ShadowsHL *p, gboolean mask);
double sh_weight(const ShadowsHL *p, double m, gboolean dark);
GdkPixbuf *img_clarity(GdkPixbuf *src, double amount, double radius);
GdkPixbuf *img_resize(GdkPixbuf *src, int w, int h);
enum { ROT_CROP, ROT_CROP_MAX, ROT_KEEP, ROT_EXPAND };
void img_rotate_size(int w, int h, double degrees, int mode, double *ow, double *oh);
GdkPixbuf *img_rotate_any(GdkPixbuf *src, double degrees, int mode, const GdkRGBA *bg);
GdkPixbuf *img_border(GdkPixbuf *src, int width, const GdkRGBA *color);
GdkPixbuf *img_text(GdkPixbuf *src, const char *text, const char *font, const GdkRGBA *color,
                    int position, const int *rect, gboolean shadow);
void img_histogram(GdkPixbuf *pb, guint hist[3][256]);

/* curves.c: tone dialogs; preview is called with the combined lookup table on every change */
typedef void (*LutPreviewFn)(gpointer data, guchar lut[3][256]);
gboolean curves_dialog(GtkWindow *parent, GdkPixbuf *img, guchar out[3][256], LutPreviewFn preview, gpointer data);
gboolean levels_dialog(GtkWindow *parent, GdkPixbuf *img, guchar out[3][256], LutPreviewFn preview, gpointer data);

/* retouch.c: drawing and retouching window; done receives the edited image on Apply */
enum { RETOUCH_DRAW, RETOUCH_CLONE, RETOUCH_HEAL, RETOUCH_BRUSHES };
typedef void (*RetouchDone)(GdkPixbuf *result, gpointer data);
void retouch_open(GtkWindow *parent, GdkPixbuf *img, int start_tool, RetouchDone done, gpointer data);

/* metadata.c: EXIF/XMP/ICC reading, editing and lossless JPEG metadata handling */
struct _ExifData *exif_from_file(const char *path);   /* NULL if none */
char *exif_summary(const char *path);              /* a few camera lines, NULL if none */
void metadata_window(GtkWindow *parent, const char *path);
/* Copies EXIF from src to the freshly written JPEG dst, fixing orientation and size. */
gboolean meta_copy_exif(const char *src, const char *dst, int width, int height);
gboolean meta_strip(const char *path, GError **err);
int meta_orientation(const char *path);                       /* EXIF orientation 1..8 */
gboolean meta_update_dims(const char *path, int width, int height);
GDateTime *meta_date_taken(const char *path, gboolean *from_exif);
gboolean meta_set_software(const char *path);   /* JPEG: EXIF Software = AndView */

/* jpegcrop.c: lossless JPEG crop in file pixel coordinates (top-left snaps to the block grid) */
gboolean jpeg_crop_info(const char *path, int *w, int *h, int *mcu_w, int *mcu_h);
gboolean jpeg_lossless_crop(const char *src, const char *dst, int x, int y, int w, int h, GError **err);

/* crop.c: crop board; done gets the cropped image, saved is told about files written */
typedef void (*CropSaved)(const char *path, gpointer data);
void crop_open(GtkWindow *parent, GdkPixbuf *img, const char *path, gboolean modified, const int *init_rect,
               RetouchDone done, CropSaved saved, gpointer data);

/* rotate.c: rotate/straighten board with grid, straighten line and auto crop */
void rotate_open(GtkWindow *parent, GdkPixbuf *img, RetouchDone done, gpointer data);
/* edit lab board: quick, stackable edges / blur-sharpen / brightness-contrast / channel edits */
void lab_open(GtkWindow *parent, GdkPixbuf *img, RetouchDone done, gpointer data);
/* measure board: distances scaled by sensor size, pixel pitch or a reference length;
 * done receives the image with the measurements drawn on it */
void measure_open(GtkWindow *parent, GdkPixbuf *img, const char *path, RetouchDone done, gpointer data);

/* colormgmt.c: embedded ICC profiles converted to sRGB (LittleCMS at run time) */
typedef struct {
    int w, h, orientation;   /* orientation: TIFF tag value, 0 if unknown */
    guint16 *v16;            /* RGB, 16 bit, w*h*3; alpha flattened on white */
    guchar *icc;
    gsize icc_len;
    char *mode;
} HiDepth;
gboolean cms_available(void);
char *icc_description(const guchar *icc, gsize len);
gboolean icc_is_srgb(const guchar *icc, gsize len);
gboolean icc_to_srgb8(const guchar *icc, gsize len, GdkPixbuf *pb);
GdkPixbuf *icc_to_srgb16(const guchar *icc, gsize len, const guint16 *v16, int w, int h);
guchar *icc_from_file(const char *path, gsize *len);
gboolean color_manage(GdkPixbuf *pb, const char *path);   /* in place, TRUE if converted */
char *icc_profile_label(const char *path);   /* for the info overlay */
gboolean srgb_to_icc8(const guchar *icc, gsize len, GdkPixbuf *pb);   /* in place, for saving */
guchar *output_profile(const char *source, int space, gsize *len, gboolean *convert);
void *icc_xyz_new(const guchar *icc, gsize len);                 /* profile RGB -> XYZ, NULL if none */
void icc_xyz_run(void *xf, const double *rgb, double *xyz, int n); /* 0..1 RGB -> XYZ D65 */
void icc_xyz_free(void *xf);
gboolean hidepth_load(const char *path, HiDepth *hd);
void hidepth_clear(HiDepth *hd);

/* colorboard.c: Color Analysis board (port of Color Inspector AA). With edited set, the
 * edited pixels are measured instead of the file at path. */
void color_board_open(GtkWindow *parent, const char *path, GdkPixbuf *edited);

/* qrboard.c: QR Code board (zbar at run time); init_rect: x, y, w, h to read at once, or NULL */
gboolean qr_available(void);
void qr_board_open(GtkWindow *parent, GdkPixbuf *img, const int *init_rect);

/* browser.c */
Browser *browser_new(const char *dir);
void browser_open_file(Browser *b, const char *path);
void browser_open_external(Browser *b, const char *path);
void browser_reload(Browser *b);
void browser_update_drives(Browser *b);   /* a drive was connected or removed */
void browser_refresh_file(Browser *b, const char *path);
GPtrArray *browser_selected(Browser *b);   /* selected image paths, possibly empty */
/* The viewer is a page of the browser window (one window, two modes). */
GtkWindow *browser_window(Browser *b);
GtkWidget *browser_viewer_page(Browser *b);
gboolean browser_viewer_mode(Browser *b);
void browser_set_mode(Browser *b, gboolean viewer, const char *select);
void browser_attach_viewer(Browser *b, GtkWidget *page);

/* viewer.c: takes ownership of files (array of g_free'd paths) */
/* Shows the viewer page; reuses the existing viewer, asking first if its image was edited. */
void viewer_open(Browser *b, GPtrArray *files, int index, gboolean fullscreen, gboolean slideshow);
void viewer_resume(Browser *b);              /* back to the viewer as it was left */
enum { TOOL_CROP, TOOL_ROTATE, TOOL_RETOUCH, TOOL_LAB, TOOL_COLOR, TOOL_MEASURE, TOOL_QR };
void viewer_tool(Browser *b, int tool);      /* opens a board on the viewer's image */
gboolean viewer_confirm_close(Browser *b);   /* FALSE if the user keeps unsaved edits */

/* compare.c */
void compare_open(GtkWindow *parent, GPtrArray *files);

/* batch.c */
void batch_convert_dialog(GtkWindow *parent, GPtrArray *files, Browser *b);
/* renames in place: files holds the new paths afterwards */
void batch_rename_dialog(GtkWindow *parent, GPtrArray *files, Browser *b);

#endif
