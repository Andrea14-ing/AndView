/* main.c - AndView entry point: andview [folder | image] */
#include "common.h"
#include <glib/gstdio.h>

static const int icon_sizes[] = {16, 24, 32, 48, 64, 128, 256, 512};

/* Every window gets the embedded icon in all its sizes. Docks and launchers look icons up by
 * name (Icon=andview) instead: when the program is not installed, the embedded icons are
 * copied once into the user's icon theme so that name resolves too. */
static void setup_icons(void)
{
    GList *list = NULL;
    for (int i = G_N_ELEMENTS(icon_sizes) - 1; i >= 0; i--) {
        char *res = g_strdup_printf("/org/andview/icons/%d.png", icon_sizes[i]);
        GdkPixbuf *pb = gdk_pixbuf_new_from_resource(res, NULL);
        if (pb)
            list = g_list_prepend(list, pb);
        g_free(res);
    }
    gtk_window_set_default_icon_list(list);
    g_list_free_full(list, g_object_unref);

    if (gtk_icon_theme_has_icon(gtk_icon_theme_get_default(), APP_ID))
        return;
    for (gsize i = 0; i < G_N_ELEMENTS(icon_sizes); i++) {
        char *sz = g_strdup_printf("%dx%d", icon_sizes[i], icon_sizes[i]);
        char *dir = g_build_filename(g_get_user_data_dir(), "icons", "hicolor", sz, "apps", NULL);
        char *file = g_build_filename(dir, APP_ID ".png", NULL);
        char *res = g_strdup_printf("/org/andview/icons/%d.png", icon_sizes[i]);
        GBytes *data = g_resources_lookup_data(res, 0, NULL);
        if (data && !g_file_test(file, G_FILE_TEST_EXISTS) && g_mkdir_with_parents(dir, 0755) == 0) {
            gsize n;
            const char *p = g_bytes_get_data(data, &n);
            g_file_set_contents(file, p, n, NULL);
        }
        if (data)
            g_bytes_unref(data);
        g_free(sz), g_free(dir), g_free(file), g_free(res);
    }
}

/* Single instance: the first launch owns APP_BUS_ID on the session bus; a later launch hands
 * its file or folder to it over D-Bus and quits. GtkApplication passes the launcher's startup
 * token along, so the window may come to the front. Without a session bus every launch runs
 * on its own, as before. */
static Browser *main_browser;

static void on_open(GApplication *app, GFile **files, int n, const char *hint, gpointer unused)
{
    char *p = n ? g_file_get_path(files[0]) : NULL;
    browser_open_external(main_browser, p);
    g_free(p);
}

static void on_activate(GApplication *app, gpointer unused)
{
    browser_open_external(main_browser, NULL);
}

int main(int argc, char **argv)
{
    gtk_init(&argc, &argv);
    g_set_application_name(APP_NAME);
    GtkApplication *app = gtk_application_new(APP_BUS_ID, G_APPLICATION_HANDLES_OPEN);
    if (g_application_register(G_APPLICATION(app), NULL, NULL) && g_application_get_is_remote(G_APPLICATION(app))) {
        int st = g_application_run(G_APPLICATION(app), argc, argv);   /* sends open or activate */
        g_object_unref(app);
        return st;
    }
    setup_icons();
    formats_init();
    settings_load();

    char *dir = NULL, *file = NULL;
    if (argc > 1) {
        char *p = g_canonicalize_filename(argv[1], NULL);
        if (g_file_test(p, G_FILE_TEST_IS_DIR)) {
            dir = p;
        } else if (g_file_test(p, G_FILE_TEST_IS_REGULAR)) {
            file = p;
            dir = g_path_get_dirname(p);
        } else {
            g_printerr("%s: file or folder not found: %s\n", APP_NAME, argv[1]);
            g_free(p);
        }
    }
    if (!dir && settings.last_dir && g_file_test(settings.last_dir, G_FILE_TEST_IS_DIR))
        dir = g_strdup(settings.last_dir);
    if (!dir) {
        const char *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
        dir = g_strdup(pics && g_file_test(pics, G_FILE_TEST_IS_DIR) ? pics : g_get_home_dir());
    }

    Browser *b = browser_new(dir);
    if (file)
        browser_open_file(b, file);
    main_browser = b;
    g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    gtk_main();
    g_object_unref(app);

    g_free(file);
    g_free(dir);
    return 0;
}
