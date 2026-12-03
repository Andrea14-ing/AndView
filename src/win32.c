/* win32.c - everything that talks to Windows directly: single instance, Recycle Bin, shell
 * thumbnails, drives, dark mode and file name rules. Paths are UTF-8 everywhere else in the
 * program and become UTF-16 only here. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <dbt.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <errno.h>
#include <string.h>
#include "common.h"
#include <glib/gstdio.h>
#include <gdk/gdkwin32.h>

static wchar_t *wide(const char *s)
{
    return (wchar_t *)g_utf8_to_utf16(s, -1, NULL, NULL, NULL);
}

/* ---------- paths ---------- */

/* Windows file names ignore case, so two spellings can mean the same file. */
gboolean path_same(const char *a, const char *b)
{
    if (!a || !b)
        return a == b;
    if (!strcmp(a, b))
        return TRUE;
    wchar_t *wa = wide(a), *wb = wide(b);
    gboolean r = wa && wb && CompareStringOrdinal(wa, -1, wb, -1, TRUE) == CSTR_EQUAL;
    g_free(wa);
    g_free(wb);
    return r;
}

/* The order of File Explorer: case ignored, numbers by value. */
int name_order(const char *a, const char *b)
{
    wchar_t *wa = wide(a), *wb = wide(b);
    int r = wa && wb ? StrCmpLogicalW(wa, wb) : 0;
    g_free(wa);
    g_free(wb);
    return r ? r : strcmp(a, b);
}

/* The dot of the file name's extension, NULL if it has none. */
const char *path_dot(const char *path)
{
    const char *dot = strrchr(path, '.');
    return dot && !strpbrk(dot, "/\\") ? dot : NULL;
}

/* Absolute path with backslashes, long names and an upper-case drive letter. */
char *path_absolute(const char *path)
{
    /* "D:" alone means the current folder of that drive: the drive itself is what people mean */
    char *t = g_ascii_isalpha(path[0]) && path[1] == ':' && !path[2] ? g_strconcat(path, "\\", NULL) : g_strdup(path);
    char *p = g_canonicalize_filename(t, NULL);
    g_free(t);
    wchar_t *w = wide(p);
    DWORD n = w ? GetLongPathNameW(w, NULL, 0) : 0;
    if (n) {
        wchar_t *l = g_new(wchar_t, n);
        if (GetLongPathNameW(w, l, n)) {
            char *u = g_utf16_to_utf8((gunichar2 *)l, -1, NULL, NULL, NULL);
            if (u) {
                g_free(p);
                p = u;
            }
        }
        g_free(l);
    }
    g_free(w);
    if (p[0] && p[1] == ':')
        p[0] = g_ascii_toupper(p[0]);
    return p;
}

/* Hidden in Explorer, or by its name as on Linux. */
gboolean file_hidden(const char *path)
{
    char *base = g_path_get_basename(path);
    gboolean r = base[0] == '.';
    g_free(base);
    if (!r) {
        wchar_t *w = wide(path);
        DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
        r = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_HIDDEN);
        g_free(w);
    }
    return r;
}

/* Characters Windows does not allow in names become '-'. A ':' is worse than refused: it
 * would write the data into a hidden stream of another file. */
void clean_file_name(char *name)
{
    for (char *p = name; *p; p++)
        if (strchr("\\/:*?\"<>|", *p) || (guchar)*p < 32)
            *p = '-';
}

gboolean file_name_valid(const char *name)
{
    return *name && !strpbrk(name, "\\/:*?\"<>|");
}

/* Moves tmp over path. A file that is being read (a thumbnail, the virus scanner) cannot be
 * replaced on Windows, so it is tried again for a while. */
gboolean file_replace(const char *tmp, const char *path)
{
    for (int i = 0;; i++) {
        if (g_rename(tmp, path) == 0)
            return TRUE;
        if (i == 20 || (errno != EACCES && errno != EPERM))
            return FALSE;
        g_usleep(50000);
    }
}

/* ---------- other programs ---------- */

/* Opens a file or a web address with the program Windows associates with it. */
gboolean open_with_system(const char *target)
{
    wchar_t *w = wide(target);
    INT_PTR r = w ? (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) : 0;
    g_free(w);
    return r > 32;
}

/* The picture Explorer shows for a file, at most size pixels. Runs in worker threads. */
GdkPixbuf *shell_thumbnail(const char *path, int size)
{
    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    wchar_t *w = wide(path);
    IShellItemImageFactory *f = NULL;
    HBITMAP bmp = NULL;
    GdkPixbuf *pb = NULL;
    if (w && SUCCEEDED(SHCreateItemFromParsingName(w, NULL, &IID_IShellItemImageFactory, (void **)&f))) {
        SIZE sz = {size, size};
        if (FAILED(IShellItemImageFactory_GetImage(f, sz, SIIGBF_RESIZETOFIT | SIIGBF_THUMBNAILONLY, &bmp)))
            bmp = NULL;
        IShellItemImageFactory_Release(f);
    }
    BITMAP b;
    if (bmp && GetObjectW(bmp, sizeof b, &b) && b.bmWidth > 0 && b.bmHeight != 0) {
        int bw = b.bmWidth, bh = ABS(b.bmHeight);
        BITMAPINFO bi = {.bmiHeader = {sizeof(BITMAPINFOHEADER), bw, -bh, 1, 32, BI_RGB, 0, 0, 0, 0, 0}};
        guchar *px = g_malloc((gsize)bw * bh * 4);
        HDC dc = CreateCompatibleDC(NULL);
        if (GetDIBits(dc, bmp, 0, bh, px, &bi, DIB_RGB_COLORS) == bh) {
            pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, bw, bh);
            for (int y = 0; y < bh; y++) {
                const guchar *s = px + (gsize)y * bw * 4;
                guchar *d = gdk_pixbuf_get_pixels(pb) + (gsize)y * gdk_pixbuf_get_rowstride(pb);
                for (int x = 0; x < bw; x++, s += 4, d += 3)
                    d[0] = s[2], d[1] = s[1], d[2] = s[0];
            }
        }
        DeleteDC(dc);
        g_free(px);
    }
    if (bmp)
        DeleteObject(bmp);
    g_free(w);
    if (SUCCEEDED(co))
        CoUninitialize();
    return pb;
}

/* ---------- Recycle Bin ----------
 * GIO's g_file_trash() deletes for good, without a word, where there is no Recycle Bin (USB
 * sticks, network shares). IFileOperation tells beforehand through a progress sink, which
 * stops the operation in that case. */

typedef struct { IFileOperationProgressSink iface; LONG ref; gboolean no_bin; } Sink;

static HRESULT STDMETHODCALLTYPE sink_qi(IFileOperationProgressSink *s, REFIID id, void **out)
{
    if (IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IFileOperationProgressSink)) {
        *out = s;
        InterlockedIncrement(&((Sink *)s)->ref);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
/* the sink lives on the stack of trash_path(), longer than the operation that uses it */
static ULONG STDMETHODCALLTYPE sink_ref(IFileOperationProgressSink *s) { return InterlockedIncrement(&((Sink *)s)->ref); }
static ULONG STDMETHODCALLTYPE sink_unref(IFileOperationProgressSink *s) { return InterlockedDecrement(&((Sink *)s)->ref); }
static HRESULT STDMETHODCALLTYPE sink_start(IFileOperationProgressSink *s) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_finish(IFileOperationProgressSink *s, HRESULT r) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_pre_rename(IFileOperationProgressSink *s, DWORD f, IShellItem *i, LPCWSTR n) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_post_rename(IFileOperationProgressSink *s, DWORD f, IShellItem *i, LPCWSTR n, HRESULT r, IShellItem *c) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_pre_move(IFileOperationProgressSink *s, DWORD f, IShellItem *i, IShellItem *d, LPCWSTR n) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_post_move(IFileOperationProgressSink *s, DWORD f, IShellItem *i, IShellItem *d, LPCWSTR n, HRESULT r, IShellItem *c) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_pre_delete(IFileOperationProgressSink *s, DWORD flags, IShellItem *i)
{
    if (flags & TSF_DELETE_RECYCLE_IF_POSSIBLE)
        return S_OK;
    ((Sink *)s)->no_bin = TRUE;
    return E_ABORT;
}
static HRESULT STDMETHODCALLTYPE sink_post_delete(IFileOperationProgressSink *s, DWORD f, IShellItem *i, HRESULT r, IShellItem *c) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_pre_new(IFileOperationProgressSink *s, DWORD f, IShellItem *d, LPCWSTR n) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_post_new(IFileOperationProgressSink *s, DWORD f, IShellItem *d, LPCWSTR n, LPCWSTR t, DWORD a, HRESULT r, IShellItem *c) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_update(IFileOperationProgressSink *s, UINT t, UINT d) { return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_timer(IFileOperationProgressSink *s) { return S_OK; }

static IFileOperationProgressSinkVtbl sink_vtbl = {
    .QueryInterface = sink_qi, .AddRef = sink_ref, .Release = sink_unref,
    .StartOperations = sink_start, .FinishOperations = sink_finish,
    .PreRenameItem = sink_pre_rename, .PostRenameItem = sink_post_rename,
    .PreMoveItem = sink_pre_move, .PostMoveItem = sink_post_move,
    .PreCopyItem = sink_pre_move, .PostCopyItem = sink_post_move,
    .PreDeleteItem = sink_pre_delete, .PostDeleteItem = sink_post_delete,
    .PreNewItem = sink_pre_new, .PostNewItem = sink_post_new,
    .UpdateProgress = sink_update, .ResetTimer = sink_timer, .PauseTimer = sink_timer, .ResumeTimer = sink_timer,
};

/* Moves a file to the Recycle Bin; G_IO_ERROR_NOT_SUPPORTED where there is none. */
gboolean trash_path(const char *path, GError **err)
{
    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    Sink sink = {{&sink_vtbl}, 1, FALSE};
    IFileOperation *op = NULL;
    IShellItem *item = NULL;
    BOOL aborted = FALSE;
    wchar_t *w = wide(path);
    HRESULT r = w ? CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_ALL, &IID_IFileOperation, (void **)&op) : E_INVALIDARG;
    if (SUCCEEDED(r))
        r = IFileOperation_SetOperationFlags(op, FOF_NO_UI | FOF_ALLOWUNDO | FOFX_EARLYFAILURE | FOFX_RECYCLEONDELETE);
    if (SUCCEEDED(r))
        r = SHCreateItemFromParsingName(w, NULL, &IID_IShellItem, (void **)&item);
    if (SUCCEEDED(r))
        r = IFileOperation_DeleteItem(op, item, &sink.iface);
    if (SUCCEEDED(r))
        r = IFileOperation_PerformOperations(op);
    if (SUCCEEDED(r))
        IFileOperation_GetAnyOperationsAborted(op, &aborted);
    if (item)
        IShellItem_Release(item);
    if (op)
        IFileOperation_Release(op);
    g_free(w);
    if (SUCCEEDED(co))
        CoUninitialize();
    if (sink.no_bin) {
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "This location has no Recycle Bin.");
        return FALSE;
    }
    if (FAILED(r) || aborted) {
        char *m = FAILED(r) ? g_win32_error_message(HRESULT_FACILITY(r) == FACILITY_WIN32 ? HRESULT_CODE(r) : (int)r) : NULL;
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", m && *m ? m : "The file could not be moved to the Recycle Bin.");
        g_free(m);
        return FALSE;
    }
    return TRUE;
}

/* ---------- drives ---------- */

/* Calls add(name, "X:\", data) for every drive that can be opened now. */
void drives_foreach(void (*add)(const char *name, const char *path, gpointer data), gpointer data)
{
    DWORD old, mask = GetLogicalDrives();
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, &old);   /* no "insert a disk" box for empty card readers */
    for (int i = 0; i < 26; i++) {
        if (!(mask >> i & 1))
            continue;
        wchar_t root[] = {L'A' + i, L':', L'\\', 0}, label[MAX_PATH + 1] = L"";
        char path[] = {'A' + i, ':', '\\', 0};
        /* network drives are not asked anything: one that is away blocks for many seconds */
        gboolean net = GetDriveTypeW(root) == DRIVE_REMOTE;
        if (!net && !GetVolumeInformationW(root, label, G_N_ELEMENTS(label), NULL, NULL, NULL, NULL, 0))
            continue;
        char *l = g_utf16_to_utf8((gunichar2 *)label, -1, NULL, NULL, NULL);
        char *name = g_strdup_printf("%s (%c:)", net ? "Network Drive" : l && *l ? l : "Drive", 'A' + i);
        add(name, path, data);
        g_free(name);
        g_free(l);
    }
    SetThreadErrorMode(old, NULL);
}

/* ---------- appearance ---------- */

static gboolean title_dark(GSignalInvocationHint *h, guint n, const GValue *v, gpointer data)
{
    GtkWidget *w = g_value_get_object(v);
    if (GTK_IS_WINDOW(w) && gtk_widget_get_window(w)) {
        BOOL on = TRUE;
        HWND hwnd = gdk_win32_window_get_handle(gtk_widget_get_window(w));
        if (FAILED(DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &on, sizeof on)))
            DwmSetWindowAttribute(hwnd, 19, &on, sizeof on);   /* its number before Windows 10 2004 */
    }
    return TRUE;
}

/* Follows the light or dark app mode chosen in Windows. The icon theme has the toolbar icons
 * only as symbolic ones, drawn in the text color. */
void setup_appearance(void)
{
    DWORD light = 1, n = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &n);
    if (!light) {
        g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
        g_signal_add_emission_hook(g_signal_lookup("realize", GTK_TYPE_WIDGET), 0, title_dark, NULL, NULL);
    }
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, "toolbar image, button image { -gtk-icon-style: symbolic; }", -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
}

/* ---------- single instance ----------
 * The first launch keeps a named mutex and a hidden window. A later launch finds the mutex,
 * sends its path to the window (WM_COPYDATA) and quits. The same window hears about drives
 * that come and go. */

#define INSTANCE_CLASS L"org.andview.AndView.instance"
#define INSTANCE_MUTEX L"Local\\org.andview.AndView"
#define COPY_MAGIC 0x41564f50   /* "AVOP" */

static Browser *listener;
static guint drives_id;

gboolean instance_hand_over(const char *path)
{
    HANDLE m = CreateMutexW(NULL, FALSE, INSTANCE_MUTEX);   /* kept until the process ends */
    if (!m || GetLastError() != ERROR_ALREADY_EXISTS)
        return FALSE;
    HWND h = NULL;
    for (int i = 0; i < 100 && !(h = FindWindowW(INSTANCE_CLASS, NULL)); i++)
        Sleep(100);   /* the first launch is still starting */
    if (!h)
        return FALSE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    AllowSetForegroundWindow(pid);   /* lets its window come to the front */
    wchar_t *w = wide(path ? path : "");
    if (!w)
        return FALSE;
    COPYDATASTRUCT c = {COPY_MAGIC, (DWORD)(wcslen(w) * sizeof *w), w};
    DWORD_PTR res = 0;
    gboolean ok = SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&c, SMTO_NORMAL, 10000, &res) && res;
    g_free(w);
    return ok;
}

static gboolean open_received(gpointer path)
{
    browser_open_external(listener, *(char *)path ? path : NULL);
    g_free(path);
    return G_SOURCE_REMOVE;
}

static gboolean drives_changed(gpointer unused)
{
    drives_id = 0;
    browser_update_drives(listener);
    return G_SOURCE_REMOVE;
}

static LRESULT CALLBACK instance_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_COPYDATA) {
        const COPYDATASTRUCT *c = (const COPYDATASTRUCT *)lp;
        if (!c || c->dwData != COPY_MAGIC || c->cbData > 65536 * sizeof(wchar_t))
            return FALSE;
        char *p = c->cbData ? g_utf16_to_utf8(c->lpData, c->cbData / sizeof(wchar_t), NULL, NULL, NULL) : g_strdup("");
        if (!p)
            return FALSE;
        g_idle_add(open_received, p);   /* later: the sender is waiting for the answer */
        return TRUE;
    }
    if (msg == WM_DEVICECHANGE && (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE)) {
        if (!drives_id)
            drives_id = g_timeout_add(500, drives_changed, NULL);
        return TRUE;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void instance_listen(Browser *b)
{
    listener = b;
    WNDCLASSW wc = {.lpfnWndProc = instance_proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = INSTANCE_CLASS};
    RegisterClassW(&wc);
    /* a real window, not a message-only one: those do not hear about devices */
    CreateWindowExW(WS_EX_TOOLWINDOW, INSTANCE_CLASS, L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
}

/* ---------- LittleCMS ---------- */

void *lib_open(const char *name)
{
    wchar_t *w = wide(name);
    HMODULE m = LoadLibraryW(w);
    g_free(w);
    return m;
}

void *lib_symbol(void *lib, const char *name)
{
    return (void *)GetProcAddress(lib, name);
}
