/* libNbtLiveData.so: tiny anti-bootloop loader for BMW NBT iDrive (Plugins/NbtLiveData).
 *
 * Built without any library (-nostdlib, no NEEDED entry, no constructors, no malloc):
 * all functions come from the libc.so.3 that HmiMain3D already has loaded.
 *
 * Before dlopen'ing /var/opt/hmi/data/rw/NbtLiveData/libNbtLiveDataMain.so:
 *   1. USB kill-switch: nbt-diag-disable or nbt-diag-uninstall at root of /fs/usb0 or /fs/usb1 -> abort.
 *   2. Persistent safety flags: disabled, disabled.by.usb, disabled.by.watchdog -> abort.
 *   3. Crash-loop guard:
 *        - if main .so is missing -> abort;
 *        - if "unproven" exists -> previous boot crashed before 60 s stability mark cleared -> abort;
 *        - if "proven" does not exist -> write "unproven" (fsync + sync) before dlopen.
 *   4. dlopen(RTLD_NOW | RTLD_LOCAL), resolve pluginAppInfo, delegate create() / destroy().
 */
#include <fcntl.h>
#include <unistd.h>
#include <dlfcn.h>

#define APP_DIR "/var/opt/hmi/data/rw/NbtLiveData/"
#define MAIN_SO APP_DIR "libNbtLiveDataMain.so"
#define MARK_UNPROVEN APP_DIR "unproven"
#define MARK_PROVEN APP_DIR "proven"

struct PluginAppInfo {
    unsigned short major, minor;
    const char *name, *vendor;
    void *(*create)(void *, const char *, const void *, const void *);
    void (*destroy)(void *);
};

typedef char NbtDiagLoaderInfoSize[(sizeof(struct PluginAppInfo) == 20) ? 1 : -1];

static const struct PluginAppInfo *g_real;

static int exists(const char *path)
{
    return access(path, F_OK) == 0;
}

static void touch(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        (void)fsync(fd);
        close(fd);
        sync();
    }
}

static void *create(void *dispatcher, const char *name, const void *parameters, const void *configuration)
{
    void *library;

    /* 1. Emergency USB kill-switch */
    if (exists("/fs/usb0/nbt-diag-disable") || exists("/fs/usb1/nbt-diag-disable") ||
        exists("/fs/usb0/nbt-diag-uninstall") || exists("/fs/usb1/nbt-diag-uninstall")) {
        return 0;
    }

    /* 2. Persistent safety flags */
    if (exists(APP_DIR "disabled") || exists(APP_DIR "disabled.by.usb") ||
        exists(APP_DIR "disabled.by.watchdog")) {
        return 0;
    }

    /* 3. Binary presence & crash-loop (unproven/proven) guard */
    if (!exists(MAIN_SO)) {
        return 0;
    }
    if (exists(MARK_UNPROVEN)) {
        return 0;
    }
    if (!exists(MARK_PROVEN)) {
        touch(MARK_UNPROVEN);
    }

    /* 4. Load isolated real plugin */
    library = dlopen(MAIN_SO, RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        return 0;
    }
    g_real = (const struct PluginAppInfo *)dlsym(library, "pluginAppInfo");
    if (!g_real || !g_real->create) {
        g_real = 0;
        return 0;
    }
    return g_real->create(dispatcher, name, parameters, configuration);
}

static void destroy(void *app)
{
    if (g_real && g_real->destroy) {
        g_real->destroy(app);
    }
}

const struct PluginAppInfo pluginAppInfo = {
    1, 0, "NbtLiveData", "NBT-LiveData", create, destroy
};
