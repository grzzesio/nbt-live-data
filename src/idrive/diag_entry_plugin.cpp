// libNbtLiveDataMain.so - isolated BMW NBT iDrive HMI plugin ("Live Data & Diagnostyka")
// Appears under ConnectedDrive (applicationType="OnlineServices" in NbtLiveData.xml).
//
// Full native multi-page iDrive UI (directly on NBT screen, no browser needed):
//   - Page 10: Main menu + quick status
//   - Page 11: Silnik (RPM, plyn, olej, boost akt/zad, moment)
//   - Page 12: Diesel / DPF (sadza, popiol, EGT, dystans od wypalania, wtrysk #1)
//   - Page 13: Benzyna (STFT, LTFT, wypadanie zaplonu)
//   - Page 14: Skrzynia EGS / xDrive (temp EGS, temp VTG, zuzycie oleju VTG)
//   - Page 15: Akumulator / IBS (napiecie, SOC, SOH)
//   - Page 16: Bledy ECU (DTC) + Skanuj / Kasuj (tylko postoj)
//   - Page 20: Info / Ochrona
//
// Strict isolation rules (anti-bootloop / zero HMI risk):
//   - ZERO sockets, ZERO UDS/HSFZ traffic, ZERO blocking I/O inside HMI callbacks.
//   - Reads only /fs/ram3/nbt-diag-summary (written atomically once per second by nbt_live_data).
//   - Polls at 1 Hz via bmw::PluginApp::post() ONLY while one of our pages is focused.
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
const char* const kClearReqFile = "/fs/ram3/nbt-diag-clear-req";

const unsigned kFocus = 1;
const unsigned kPageIds[] = { 10, 11, 12, 13, 14, 15, 16, 20 };
const unsigned kPageCount = (unsigned)(sizeof(kPageIds) / sizeof(kPageIds[0]));

const unsigned kActionScan = 41;
const unsigned kActionClear = 42;

const unsigned kSummaryMaxAgeSec = 10;
const long kProvenWaitSec = 60;

// Model cache covers all raDataModel IDs in [101..204]
const unsigned kModelMin = 100;
const unsigned kModelSpan = 112;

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

void getVal(const char* buf, const char* key, char* out, size_t outSz) {
    if (!parseField(buf, key, out, outSz) || out[0] == '\0') {
        strncpy(out, "--", outSz - 1);
        out[outSz - 1] = '\0';
    }
}

struct LiveUi {
    bmw::PluginApp* app;
    unsigned activePage;
    bool pollerPending;
    bool scanRequested;
    bool clearRequested;
    char cache[kModelSpan][48];

    struct PageSlot {
        LiveUi* ui;
        unsigned pageId;
    } pageSlots[kPageCount];

    struct Poller : public bmw::Runnable {
        LiveUi* ui;
        Poller() : ui(0) {}
        virtual void run() {
            if (!ui) return;
            ui->pollerPending = false;
            if (g_stopping || !ui->app || ui->activePage == 0) return;
            ui->refreshActivePage();
            ui->schedulePoll();
        }
    } poller;

    LiveUi() : app(0), activePage(0), pollerPending(false), scanRequested(false), clearRequested(false) {
        memset(cache, 0, sizeof(cache));
        for (unsigned i = 0; i < kPageCount; ++i) {
            pageSlots[i].ui = this;
            pageSlots[i].pageId = kPageIds[i];
        }
        poller.ui = this;
    }

    void resetCache() {
        memset(cache, 0, sizeof(cache));
    }

    void setModel(unsigned modelId, const char* text) {
        if (!app || modelId < kModelMin || modelId >= kModelMin + kModelSpan) return;
        const unsigned idx = modelId - kModelMin;
        char clamped[44];
        strncpy(clamped, text, sizeof(clamped) - 1);
        clamped[sizeof(clamped) - 1] = '\0';
        if (strcmp(cache[idx], clamped) == 0) return;
        strncpy(cache[idx], clamped, sizeof(cache[idx]) - 1);
        cache[idx][sizeof(cache[idx]) - 1] = '\0';
        app->updateModel(modelId, clamped);
    }

    void schedulePoll() {
        if (g_stopping || !app || activePage == 0 || activePage == 20 || pollerPending) return;
        pollerPending = true;
        app->post(&poller, 1000);
    }

    bool readSummary(char* buf, size_t bufSz) {
        buf[0] = '\0';
        struct stat st;
        const time_t now = time(0);
        if (stat(kSummaryFile, &st) != 0) return false;
        if (now >= st.st_mtime && (unsigned)(now - st.st_mtime) > kSummaryMaxAgeSec) return false;
        const int fd = open(kSummaryFile, O_RDONLY);
        if (fd < 0) return false;
        const ssize_t n = read(fd, buf, bufSz - 1);
        close(fd);
        if (n <= 0) return false;
        buf[n] = '\0';
        return true;
    }

    void refreshActivePage() {
        if (activePage == 20) {
            const bool isProven = (access(kMarkProven, F_OK) == 0);
            setModel(201, "WWW: http://169.254.199.99:8090/");
            setModel(202, "Ochrona: USB kill-switch + watchdog");
            setModel(203, isProven ? "Status pluginu: proven (OK)" : "Status pluginu: testowanie (60s)");
            setModel(204, "Blokada zapisu: predkosc > 0 km/h");
            return;
        }

        char buf[1536];
        const bool fresh = readSummary(buf, sizeof(buf));
        char line[48];
        char v1[24], v2[24], v3[24];

        if (activePage == 10) {
            if (!fresh) {
                setModel(101, "Status: Demon nie uruchomiony");
                setModel(102, "Poczekaj 25s lub uruchom instalator");
            } else {
                char conn[12], sim[12], dtc[12];
                getVal(buf, "connected", conn, sizeof(conn));
                getVal(buf, "simulated", sim, sizeof(sim));
                getVal(buf, "dtc_count", dtc, sizeof(dtc));
                if (strcmp(conn, "1") != 0) {
                    snprintf(line, sizeof(line), "Status: Brak HSFZ | Bledy: %s", dtc);
                } else if (strcmp(sim, "1") == 0) {
                    snprintf(line, sizeof(line), "Status: SYMULATOR | Bledy: %s", dtc);
                } else {
                    snprintf(line, sizeof(line), "Status: HSFZ OK | Bledy: %s", dtc);
                }
                setModel(101, line);
                getVal(buf, "coolant", v1, sizeof(v1));
                getVal(buf, "oil_temp", v2, sizeof(v2));
                getVal(buf, "batt_v", v3, sizeof(v3));
                snprintf(line, sizeof(line), "Plyn:%sC Olej:%sC Aku:%sV", v1, v2, v3);
                setModel(102, line);
            }
        } else if (activePage == 11) {
            // Silnik
            if (!fresh) {
                setModel(111, "Demon nie uruchomiony");
                for (unsigned m = 112; m <= 116; ++m) setModel(m, "");
                return;
            }
            getVal(buf, "rpm", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Obroty silnika: %s rpm", v1);
            setModel(111, line);
            getVal(buf, "coolant", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Temp. plynu chlodz.: %s C", v1);
            setModel(112, line);
            getVal(buf, "oil_temp", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Temp. oleju silnika: %s C", v1);
            setModel(113, line);
            getVal(buf, "boost_act", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Doladowanie akt.: %s mbar", v1);
            setModel(114, line);
            getVal(buf, "boost_tgt", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Doladowanie zad.: %s mbar", v1);
            setModel(115, line);
            getVal(buf, "torque", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Moment obrotowy: %s Nm", v1);
            setModel(116, line);
        } else if (activePage == 12) {
            // Diesel / DPF
            if (!fresh) {
                setModel(121, "Demon nie uruchomiony");
                for (unsigned m = 122; m <= 125; ++m) setModel(m, "");
                return;
            }
            getVal(buf, "dpf_soot", v1, sizeof(v1));
            snprintf(line, sizeof(line), "DPF masa sadzy: %s g", v1);
            setModel(121, line);
            getVal(buf, "dpf_ash", v1, sizeof(v1));
            snprintf(line, sizeof(line), "DPF masa popiolu: %s g", v1);
            setModel(122, line);
            getVal(buf, "egt", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Temp. spalin EGT: %s C", v1);
            setModel(123, line);
            getVal(buf, "dpf_dist", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Od wypalania: %s km", v1);
            setModel(124, line);
            getVal(buf, "inj1_corr", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Korekta wtrysku #1: %s mg", v1);
            setModel(125, line);
        } else if (activePage == 13) {
            // Benzyna
            if (!fresh) {
                setModel(131, "Demon nie uruchomiony");
                setModel(132, "");
                setModel(133, "");
                return;
            }
            getVal(buf, "stft", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Korekta paliwa STFT: %s %%", v1);
            setModel(131, line);
            getVal(buf, "ltft", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Korekta paliwa LTFT: %s %%", v1);
            setModel(132, line);
            getVal(buf, "misfire", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Wypadanie zaplonu: %s cnt", v1);
            setModel(133, line);
        } else if (activePage == 14) {
            // Skrzynia EGS / xDrive
            if (!fresh) {
                setModel(141, "Demon nie uruchomiony");
                setModel(142, "");
                setModel(143, "");
                return;
            }
            getVal(buf, "egs_temp", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Temp. oleju EGS: %s C", v1);
            setModel(141, line);
            getVal(buf, "vtg_temp", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Temp. xDrive VTG: %s C", v1);
            setModel(142, line);
            getVal(buf, "vtg_wear", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Zuzycie oleju xDrive: %s %%", v1);
            setModel(143, line);
        } else if (activePage == 15) {
            // Akumulator / IBS
            if (!fresh) {
                setModel(151, "Demon nie uruchomiony");
                setModel(152, "");
                setModel(153, "");
                return;
            }
            getVal(buf, "batt_v", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Napiecie akumulatora: %s V", v1);
            setModel(151, line);
            getVal(buf, "batt_soc", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Naladowanie (SOC): %s %%", v1);
            setModel(152, line);
            getVal(buf, "batt_soh", v1, sizeof(v1));
            snprintf(line, sizeof(line), "Kondycja (SOH): %s %%", v1);
            setModel(153, line);
        } else if (activePage == 16) {
            // Bledy ECU (DTC)
            if (scanRequested && access(kScanReqFile, F_OK) != 0) scanRequested = false;
            if (clearRequested && access(kClearReqFile, F_OK) != 0) clearRequested = false;
            if (!fresh) {
                setModel(161, "Demon nie uruchomiony");
                for (unsigned m = 162; m <= 165; ++m) setModel(m, "");
                return;
            }
            char dtc[12], locked[12];
            getVal(buf, "dtc_count", dtc, sizeof(dtc));
            getVal(buf, "write_locked", locked, sizeof(locked));
            if (scanRequested) {
                setModel(161, "Skanowanie 8 sterownikow...");
            } else if (clearRequested) {
                setModel(161, strcmp(locked, "1") == 0 ? "Zablokowane podczas jazdy!" : "Kasowanie bledow ECU...");
            } else if (atoi(dtc) > 0) {
                snprintf(line, sizeof(line), "Znalezione bledy ECU: %s", dtc);
                setModel(161, line);
            } else {
                setModel(161, "Brak bledow ECU (0)");
            }
            for (unsigned i = 0; i < 4; ++i) {
                char key[16], dtxt[48];
                snprintf(key, sizeof(key), "dtc_%u", i);
                dtxt[0] = '\0';
                parseField(buf, key, dtxt, sizeof(dtxt));
                setModel(162 + i, dtxt);
            }
        }
    }

    static bool onPageFocus(void* self, const bmw::Parcel& parcel) {
        PageSlot* slot = static_cast<PageSlot*>(self);
        LiveUi* ui = slot->ui;
        bool focused = false;
        if (!parcel.readBool(focused)) return false;
        if (focused) {
            ui->activePage = slot->pageId;
            ui->refreshActivePage();
            ui->schedulePoll();
        } else if (ui->activePage == slot->pageId) {
            ui->activePage = 0;
        }
        return true;
    }

    static bool onScanAction(void* self, const bmw::Parcel&) {
        LiveUi* ui = static_cast<LiveUi*>(self);
        const int fd = open(kScanReqFile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        ui->scanRequested = true;
        ui->setModel(161, "Skanowanie 8 sterownikow...");
        ui->schedulePoll();
        return true;
    }

    static bool onClearAction(void* self, const bmw::Parcel&) {
        LiveUi* ui = static_cast<LiveUi*>(self);
        const int fd = open(kClearReqFile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        ui->clearRequested = true;
        ui->setModel(161, "Kasowanie bledow (tylko postoj)...");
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
    g_ui.activePage = 0;
    g_ui.pollerPending = false;
    g_ui.scanRequested = false;
    g_ui.clearRequested = false;
    g_ui.resetCache();

    for (unsigned i = 0; i < kPageCount; ++i) {
        bmw::ActionDelegate onFocus = { &g_ui.pageSlots[i], &LiveUi::onPageFocus };
        app->addHandler(kPageIds[i], kFocus, onFocus);
    }
    bmw::ActionDelegate scanAct = { &g_ui, &LiveUi::onScanAction };
    bmw::ActionDelegate clearAct = { &g_ui, &LiveUi::onClearAction };
    app->addHandler(kActionScan, scanAct);
    app->addHandler(kActionClear, clearAct);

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
    g_ui.activePage = 0;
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
