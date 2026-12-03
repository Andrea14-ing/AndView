/* main.c - AndView entry point: andview [folder | image] */
#include "common.h"

static const int icon_sizes[] = {16, 24, 32, 48, 64, 128, 256, 512};

/* Every window gets the embedded icon in all its sizes. */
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
}

int main(int argc, char **argv)
{
    /* argv is in the system code page and loses every other character: ask Windows for UTF-8 */
    char **args = g_win32_get_command_line();
    char *path = args[0] && args[1] && *args[1] ? path_absolute(args[1]) : NULL;
    g_strfreev(args);

    /* single instance: a running AndView opens the file or folder in its window */
    if (instance_hand_over(path)) {
        g_free(path);
        return 0;
    }

    gtk_init(&argc, &argv);
    g_set_application_name(APP_NAME);
    setup_appearance();
    setup_icons();
    formats_init();
    settings_load();

    char *dir = NULL;
    gboolean file = FALSE, missing = FALSE;
    if (path) {
        if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
            dir = g_strdup(path);
        } else if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
            file = TRUE;
            dir = g_path_get_dirname(path);
        } else {
            missing = TRUE;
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
        browser_open_file(b, path);
    else if (missing)
        browser_open_external(b, path);   /* says so in the status bar */
    instance_listen(b);
    gtk_main();

    g_free(path);
    g_free(dir);
    return 0;
}
