// libNbtLiveDataMain.so - isolated BMW NBT iDrive HMI plugin ("Live Data & Diagnostyka")
// Appears under ConnectedDrive (applicationType="OnlineServices" in NbtLiveData.xml).
//
// Strict isolation rules (anti-bootloop / zero HMI risk):
//   - ZERO sockets, ZERO UDS/HSFZ traffic, ZERO blocking I/O inside HMI callbacks.
//   - Reads only /fs/ram3/nbt-diag-summary (written atomically once per second by nbt_live_data).
//   - Triggers full 8-ECU DTC scan by touching /fs/ram3/nbt-diag-scan-req.
//   - Polls at 1 Hz via bmw::PluginApp::post() ONLY while page 10 is focused.
//   - Spawns nbt_diag_start.sh in a detached background thread via QNX spawn().
//   - Clears "unproven" and creates "proven" after 60 s of healthy uptime.
//
// Strict C++03, -fno-exceptions -fno-rtti.

#include "nbt_image_abi.hpp"

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace bmw {
class IDispatcher;
class Bundle;
class IPluginApp;

class Parcel {
public:
    Parcel(bool);
    bool readBool(bool&) const;
private:
    uint32_t storage_[5];
};

template<class R, class A1, class A2, class A3, class A4> struct Delegate {
    void* object;
    R (*stub)(void*, A1);
};
typedef Delegate<bool, const Parcel&, void, void, void> ActionDelegate;

class PluginApp {
public:
    PluginApp(IDispatcher&, BasicString<char>, const Bundle&, const Bundle&);
    ~PluginApp();
    void post(Runnable*, unsigned);
    void updateModel(unsigned, const char*);
    void addHandler(unsigned, unsigned, const ActionDelegate&);
    void addHandler(unsigned, const ActionDelegate&);
    bool start();
    void stop();
private:
    uint32_t opaque_[1024];
};
} // namespace bmw

namespace {

const char* const kStartScript = "/var/opt/hmi/data/rw/NbtLiveData/nbt_diag_start.sh";
const char* const kMarkUnproven = "/var/opt/hmi/data/rw/NbtLiveData/unproven";
const char* const kMarkProven = "/var/opt/hmi/data/rw/NbtLiveData/proven";
const char* const kSummaryFile = "/fs/ram3/nbt-diag-summary";
const char* const kScanReqFile = "/fs/ram3/nbt-diag-scan-req";

const unsigned kFocus = 1;
const unsigned kStateLive = 10;
const unsigned kStateInfo = 20;
const unsigned kActionScan = 11;

const unsigned kLiveModelFirst = 101;
const unsigned kLiveModelCount = 6;
const unsigned kInfoModelFirst = 201;
const unsigned kInfoModelCount = 4;

const unsigned kSummaryMaxAgeSec = 10;
const long kProvenWaitSec = 60;

volatile sig_atomic_t g_stopping = 0;
time_t g_startTime = 0;
bool g_created = false;
pthread_mutex_t g_createMu = PTHREAD_MUTEX_INITIALIZER;

long monoSeconds() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec;
}

void touchSync(const char* path) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        (void)fsync(fd);
        close(fd);
        sync();
    }
}

void launchDaemon() {
    if (access(kStartScript, R_OK) != 0) return;
    const int nul = open("/dev/null", O_RDWR);
    if (nul < 0) return;
    int fdmap[3] = { nul, nul, nul };
    struct inheritance inh;
    memset(&inh, 0, sizeof(inh));
    inh.flags = SPAWN_SETGROUP | SPAWN_SETSIGDEF | SPAWN_SETSIGMASK | SPAWN_NOZOMBIE;
    inh.pgroup = SPAWN_NEWPGROUP;
    sigfillset(&inh.sigdefault);
    sigemptyset(&inh.sigmask);
    char* argv[] = { (char*)"/bin/sh", (char*)kStartScript, 0 };
    char* envp[] = { (char*)"PATH=/bin:/usr/bin:/sbin:/usr/sbin:/opt/sys/bin", 0 };
    (void)spawn("/bin/sh", 3, fdmap, &inh, argv, envp);
    close(nul);
}

void* autostartThread(void*) {
    launchDaemon();
    return 0;
}

bool waitMonotonicOrStop(long endSec) {
    while (monoSeconds() < endSec) {
        if (g_stopping) return false;
        usleep(250000);
    }
    return !g_stopping;
}

void* provenThread(void*) {
    const long endSec = monoSeconds() + kProvenWaitSec;
    if (!waitMonotonicOrStop(endSec)) return 0;

    struct stat st;
    if (stat(kMarkUnproven, &st) == 0 && st.st_mtime > g_startTime + 5) {
        // Newer install replaced the mark while we were running — keep it unproven.
        return 0;
    }
    (void)unlink(kMarkUnproven);
    touchSync(kMarkProven);
    return 0;
}

bool parseField(const char* buf, const char* key, char* out, size_t outSz) {
    const size_t klen = strlen(key);
    const char* p = buf;
    while (*p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            p += klen + 1;
            size_t i = 0;
            while (p[i] && p[i] != '\n' && p[i] != '\r' && i + 1 < outSz) {
                out[i] = p[i];
                ++i;
            }
            out[i] = '\0';
            return true;
        }
        while (*p && *p != '\n') ++p;
        if (*p == '\n') ++p;
    }
    return false;
}

struct LiveUi {
    bmw::PluginApp* app;
    bool page10Focused;
    bool pollerPending;
    bool scanRequested;
    char liveCache[kLiveModelCount][48];
    char infoCache[kInfoModelCount][48];

    struct Poller : public bmw::Runnable {
        LiveUi* ui;
        Poller() : ui(0) {}
        virtual void run() {
            if (!ui) return;
            ui->pollerPending = false;
            if (g_stopping || !ui->app || !ui->page10Focused) return;
            ui->refreshLiveModels();
            ui->schedulePoll();
        }
    } poller;

    LiveUi() : app(0), page10Focused(false), pollerPending(false), scanRequested(false) {
        memset(liveCache, 0, sizeof(liveCache));
        memset(infoCache, 0, sizeof(infoCache));
        poller.ui = this;
    }

    void resetCaches() {
        memset(liveCache, 0, sizeof(liveCache));
        memset(infoCache, 0, sizeof(infoCache));
    }

    void setLiveLine(unsigned idx, const char* text) {
        if (!app || idx >= kLiveModelCount) return;
        char clamped[40];
        strncpy(clamped, text, sizeof(clamped) - 1);
        clamped[sizeof(clamped) - 1] = '\0';
        if (strcmp(liveCache[idx], clamped) == 0) return;
        strncpy(liveCache[idx], clamped, sizeof(liveCache[idx]) - 1);
        liveCache[idx][sizeof(liveCache[idx]) - 1] = '\0';
        app->updateModel(kLiveModelFirst + idx, clamped);
    }

    void setInfoLine(unsigned idx, const char* text) {
        if (!app || idx >= kInfoModelCount) return;
        char clamped[48];
        strncpy(clamped, text, sizeof(clamped) - 1);
        clamped[sizeof(clamped) - 1] = '\0';
        if (strcmp(infoCache[idx], clamped) == 0) return;
        strncpy(infoCache[idx], clamped, sizeof(infoCache[idx]) - 1);
        infoCache[idx][sizeof(infoCache[idx]) - 1] = '\0';
        app->updateModel(kInfoModelFirst + idx, clamped);
    }

    void schedulePoll() {
        if (g_stopping || !app || !page10Focused || pollerPending) return;
        pollerPending = true;
        app->post(&poller, 1000);
    }

    void refreshLiveModels() {
        char lines[kLiveModelCount][40];
        memset(lines, 0, sizeof(lines));

        struct stat st;
        const time_t now = time(0);
        const bool exists = (stat(kSummaryFile, &st) == 0);
        const bool fresh = exists && (now >= st.st_mtime ? (unsigned)(now - st.st_mtime) <= kSummaryMaxAgeSec : true);

        char buf[512];
        buf[0] = '\0';
        if (fresh) {
            const int fd = open(kSummaryFile, O_RDONLY);
            if (fd >= 0) {
                const ssize_t n = read(fd, buf, sizeof(buf) - 1);
                close(fd);
                if (n > 0) buf[n] = '\0';
            }
        }

        if (!fresh || buf[0] == '\0') {
            snprintf(lines[0], sizeof(lines[0]), "Status: Demon nie uruchomiony");
            snprintf(lines[1], sizeof(lines[1]), "Uruchom instalator lub poczekaj 25s");
            snprintf(lines[2], sizeof(lines[2]), "Panel WWW: 169.254.199.99:8090");
            snprintf(lines[3], sizeof(lines[3]), "");
            snprintf(lines[4], sizeof(lines[4]), "");
            snprintf(lines[5], sizeof(lines[5]), scanRequested ? "Skanowanie 8 sterownikow..." : "");
        } else {
            char conn[16] = "0", sim[16] = "0", dtcCnt[16] = "0", dtcTop[40] = "none";
            char rpm[16] = "-1", cool[16] = "-1", oil[16] = "-1";
            char batt[16] = "-1", dpf[16] = "-1", egs[16] = "-1", boost[16] = "-1";

            parseField(buf, "connected", conn, sizeof(conn));
            parseField(buf, "simulated", sim, sizeof(sim));
            parseField(buf, "dtc_count", dtcCnt, sizeof(dtcCnt));
            parseField(buf, "dtc_top", dtcTop, sizeof(dtcTop));
            parseField(buf, "rpm", rpm, sizeof(rpm));
            parseField(buf, "coolant", cool, sizeof(cool));
            parseField(buf, "oil_temp", oil, sizeof(oil));
            parseField(buf, "batt_v", batt, sizeof(batt));
            parseField(buf, "dpf_soot", dpf, sizeof(dpf));
            parseField(buf, "egs_temp", egs, sizeof(egs));
            parseField(buf, "boost_mbar", boost, sizeof(boost));

            if (strcmp(conn, "1") != 0) {
                snprintf(lines[0], sizeof(lines[0]), "Status: Brak polaczenia HSFZ");
            } else if (strcmp(sim, "1") == 0) {
                snprintf(lines[0], sizeof(lines[0]), "Status: SYMULATOR (OK)");
            } else {
                snprintf(lines[0], sizeof(lines[0]), "Status: Polaczono (HSFZ 6801)");
            }

            snprintf(lines[1], sizeof(lines[1]), "RPM: %s | Boost: %s mbar", rpm, boost);
            snprintf(lines[2], sizeof(lines[2]), "Plyn: %s C | Olej: %s C", cool, oil);
            snprintf(lines[3], sizeof(lines[3]), "DPF: %s g | EGS: %s C", dpf, egs);
            snprintf(lines[4], sizeof(lines[4]), "Aku: %s V", batt);

            if (scanRequested) {
                if (access(kScanReqFile, F_OK) != 0) {
                    scanRequested = false;
                }
            }
            if (scanRequested) {
                snprintf(lines[5], sizeof(lines[5]), "Skanowanie 8 sterownikow...");
            } else if (atoi(dtcCnt) > 0) {
                snprintf(lines[5], sizeof(lines[5]), "Bledy: %s (%s)", dtcCnt, dtcTop);
            } else {
                snprintf(lines[5], sizeof(lines[5]), "Bledy: 0 (brak usterki)");
            }
        }

        for (unsigned i = 0; i < kLiveModelCount; ++i) {
            setLiveLine(i, lines[i]);
        }
    }

    void refreshInfoModels() {
        const bool isProven = (access(kMarkProven, F_OK) == 0);
        setInfoLine(0, "WWW: http://169.254.199.99:8090/");
        setInfoLine(1, "Ochrona: USB kill-switch + watchdog");
        setInfoLine(2, isProven ? "Status pluginu: proven (OK)" : "Status pluginu: testowanie (60s)");
        setInfoLine(3, "Blokada zapisu: predkosc > 0 km/h");
    }

    static bool onLiveFocus(void* self, const bmw::Parcel& parcel) {
        LiveUi* ui = static_cast<LiveUi*>(self);
        bool focused = false;
        if (!parcel.readBool(focused)) return false;
        ui->page10Focused = focused;
        if (focused) {
            ui->refreshLiveModels();
            ui->schedulePoll();
        }
        return true;
    }

    static bool onInfoFocus(void* self, const bmw::Parcel& parcel) {
        LiveUi* ui = static_cast<LiveUi*>(self);
        bool focused = false;
        if (!parcel.readBool(focused)) return false;
        if (focused) {
            ui->refreshInfoModels();
        }
        return true;
    }

    static bool onScanAction(void* self, const bmw::Parcel&) {
        LiveUi* ui = static_cast<LiveUi*>(self);
        const int fd = open(kScanReqFile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        ui->scanRequested = true;
        ui->setLiveLine(5, "Skanowanie 8 sterownikow...");
        ui->schedulePoll();
        return true;
    }
};

LiveUi g_ui;

bmw::IPluginApp* create(bmw::IDispatcher& d, const char* name, const bmw::Bundle& p, const bmw::Bundle& c) {
    pthread_mutex_lock(&g_createMu);
    if (g_created) {
        pthread_mutex_unlock(&g_createMu);
        return 0;
    }
    g_created = true;
    pthread_mutex_unlock(&g_createMu);

    g_stopping = 0;
    g_startTime = time(0);

    bmw::PluginApp* app = new bmw::PluginApp(d, bmw::BasicString<char>(name), p, c);
    g_ui.app = app;
    g_ui.poller.ui = &g_ui;
    g_ui.page10Focused = false;
    g_ui.pollerPending = false;
    g_ui.scanRequested = false;
    g_ui.resetCaches();

    bmw::ActionDelegate liveFocus = { &g_ui, &LiveUi::onLiveFocus };
    bmw::ActionDelegate infoFocus = { &g_ui, &LiveUi::onInfoFocus };
    bmw::ActionDelegate scanAct = { &g_ui, &LiveUi::onScanAction };
    app->addHandler(kStateLive, kFocus, liveFocus);
    app->addHandler(kStateInfo, kFocus, infoFocus);
    app->addHandler(kActionScan, scanAct);

    (void)app->start();

    pthread_attr_t at;
    pthread_t th;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    (void)pthread_create(&th, &at, autostartThread, 0);
    if (access(kMarkUnproven, F_OK) == 0 && access(kMarkProven, F_OK) != 0) {
        (void)pthread_create(&th, &at, provenThread, 0);
    }
    pthread_attr_destroy(&at);

    return reinterpret_cast<bmw::IPluginApp*>(app);
}

void destroy(bmw::IPluginApp* p) {
    pthread_mutex_lock(&g_createMu);
    if (!g_created) {
        pthread_mutex_unlock(&g_createMu);
        return;
    }
    g_stopping = 1;
    g_ui.page10Focused = false;
    g_ui.pollerPending = false;
    g_ui.poller.ui = 0;
    bmw::PluginApp* app = reinterpret_cast<bmw::PluginApp*>(p);
    g_ui.app = 0;
    g_created = false;
    pthread_mutex_unlock(&g_createMu);

    if (app) {
        app->stop();
        delete app;
    }
}

} // namespace

struct PluginAppInfo {
    uint16_t major, minor;
    const char* name;
    const char* vendor;
    bmw::IPluginApp* (*create)(bmw::IDispatcher&, const char*, const bmw::Bundle&, const bmw::Bundle&);
    void (*destroy)(bmw::IPluginApp*);
};

typedef char InfoSize[(sizeof(PluginAppInfo) == 20) ? 1 : -1];

extern "C" {
PluginAppInfo pluginAppInfo = { 1, 0, "NbtLiveData", "NBT-LiveData", create, destroy };
}
