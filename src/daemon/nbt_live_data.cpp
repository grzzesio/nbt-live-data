// nbt_live_data - BMW F-Series Live Data & UDS Diagnostics Daemon (C++03, QNX 6.5.0 & Host)
// Supports real BMW HSFZ/UDS over TCP 6801 and --sim mode for local/emulator testing.
#include "core/cds_reader.hpp"
#include "core/dtc_db.hpp"
#include "core/hsfz_uds.hpp"
#include "core/profiles.hpp"
#include "core/sim_car.hpp"
#include "daemon/web_ui.hpp"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <deque>
#include <string>
#include <vector>

static volatile sig_atomic_t g_stop = 0;
static void onSig(int) { g_stop = 1; }

static std::string jsonEscape(const std::string& s) {
    std::string o = "\"";
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if ((unsigned char)c >= 0x20) o += c;
    }
    return o + "\"";
}

static std::string queryParam(const std::string& target, const std::string& key) {
    const size_t q = target.find('?');
    if (q == std::string::npos) return "";
    const std::string qs = target.substr(q + 1);
    const std::string pref = key + "=";
    size_t pos = 0;
    while (pos < qs.size()) {
        size_t amp = qs.find('&', pos);
        if (amp == std::string::npos) amp = qs.size();
        const std::string kv = qs.substr(pos, amp - pos);
        if (kv.size() >= pref.size() && kv.compare(0, pref.size(), pref) == 0)
            return kv.substr(pref.size());
        pos = amp + 1;
    }
    return "";
}

static void sendHttp(int fd, int code, const char* status, const char* ctype, const std::string& body) {
    char hdr[320];
    const int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %lu\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n\r\n",
        code, status, ctype, (unsigned long)body.size());
    if (n > 0) {
        (void)send(fd, hdr, (size_t)n, 0);
        if (!body.empty()) (void)send(fd, body.data(), body.size(), 0);
    }
}

static int listenHttp(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = INADDR_ANY;
    sa.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr*)&sa, sizeof(sa)) != 0 || listen(fd, 8) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void runFullDtcScan(diag::ITransport& tr,
                           std::vector<diag::DtcItem>& all,
                           int& lastDtcCount,
                           std::string& lastDtcTop,
                           std::vector<std::string>& lastDtcLines) {
    all.clear();
    for (int i = 0; i < diag::kEcuCount; ++i)
        diag::udsReadDtcs(tr, diag::kEcus[i].addr, all, 350);
    lastDtcCount = (int)all.size();
    lastDtcTop.clear();
    lastDtcLines.clear();
    for (size_t i = 0; i < all.size() && i < 2; ++i) {
        if (i > 0) lastDtcTop += ", ";
        lastDtcTop += all[i].hexCode;
    }
    for (size_t i = 0; i < all.size() && i < 4; ++i) {
        const diag::EcuDef* ed = diag::findEcu(all[i].ecu);
        char line[64];
        snprintf(line, sizeof(line), "%s %s: %s",
                 ed ? ed->shortName : "ECU",
                 all[i].hexCode.c_str(),
                 all[i].desc.c_str());
        line[38] = '\0';
        lastDtcLines.push_back(line);
    }
}

int main(int argc, char** argv) {
    bool simMode = (getenv("NBT_DIAG_SIM") != 0 && strcmp(getenv("NBT_DIAG_SIM"), "1") == 0);
    std::string hsfzHost = "auto";
    int hsfzPort = 6801;
    int httpPort = 8090;
    std::string summaryPath = "/fs/ram3/nbt-diag-summary";
    std::string scanReqPath = "/fs/ram3/nbt-diag-scan-req";
    std::string clearReqPath = "/fs/ram3/nbt-diag-clear-req";
    std::string strikesPath = "";

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--sim")) simMode = true;
        else if (!strcmp(argv[i], "--host") && i + 1 < argc) hsfzHost = argv[++i];
        else if (!strcmp(argv[i], "--hsfz-port") && i + 1 < argc) hsfzPort = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) httpPort = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--summary") && i + 1 < argc) summaryPath = argv[++i];
        else if (!strcmp(argv[i], "--scan-req") && i + 1 < argc) scanReqPath = argv[++i];
        else if (!strcmp(argv[i], "--clear-req") && i + 1 < argc) clearReqPath = argv[++i];
        else if (!strcmp(argv[i], "--strikes-file") && i + 1 < argc) strikesPath = argv[++i];
    }

    signal(SIGINT, onSig);
    signal(SIGTERM, onSig);
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    diag::SimTransport simTr;
    diag::HsfzTcpTransport tcpTr(hsfzHost, hsfzPort);
    diag::ITransport& tr = simMode ? (diag::ITransport&)simTr : (diag::ITransport&)tcpTr;
    diag::CdsSpeedReader speedReader;

    const int srv = listenHttp(httpPort);
    if (srv < 0) {
        fprintf(stderr, "[nbt_live_data] failed to bind HTTP port %d: %s\n", httpPort, strerror(errno));
        return 1;
    }

    const time_t startTime = time(0);
    bool strikesCleared = false;
    time_t lastSummaryAt = 0;
    time_t lastReconnectAt = 0;
    int lastDtcCount = 0;
    std::string lastDtcTop;
    std::vector<std::string> lastDtcLines;
    std::vector<diag::LiveMetric> lastMetrics;
    std::deque<std::string> csvLog;
    const size_t kMaxCsvRows = 300;

    printf("[nbt_live_data] started on :%d mode=%s endpoint=%s\n",
           httpPort, tr.modeName().c_str(), tr.endpoint().c_str());
    fflush(stdout);

    while (!g_stop) {
        const time_t now = time(0);

        // 3-strike bootloop circuit breaker: after 30 s of healthy uptime, clear boot_strikes
        if (!strikesCleared && !strikesPath.empty() && (now - startTime) >= 30) {
            unlink(strikesPath.c_str());
            strikesCleared = true;
            printf("[nbt_live_data] healthy >30s, cleared watchdog boot strikes\n");
            fflush(stdout);
        }

        // Periodic 1 Hz summary update for isolated iDrive HMI plugin + CSV log sample + iDrive scan trigger
        if (now != lastSummaryAt) {
            lastSummaryAt = now;
            if (!tr.isConnected() && (lastReconnectAt == 0 || (now - lastReconnectAt) >= 10)) {
                lastReconnectAt = now;
                tr.ensureConnected();
            }
            bool hasSpdTick = false;
            const double spdTick = tr.isSimulated() ? 0.0 : speedReader.readKmh(&hasSpdTick);
            const bool writeLockedTick = (!tr.isSimulated() && hasSpdTick && spdTick > 0.5);

            if (!scanReqPath.empty() && access(scanReqPath.c_str(), F_OK) == 0) {
                unlink(scanReqPath.c_str());
                if (tr.isConnected()) {
                    std::vector<diag::DtcItem> scanned;
                    runFullDtcScan(tr, scanned, lastDtcCount, lastDtcTop, lastDtcLines);
                    printf("[nbt_live_data] iDrive scan trigger: %d DTC(s) (%s)\n",
                           lastDtcCount, lastDtcTop.empty() ? "none" : lastDtcTop.c_str());
                    fflush(stdout);
                }
            }
            if (!clearReqPath.empty() && access(clearReqPath.c_str(), F_OK) == 0) {
                unlink(clearReqPath.c_str());
                if (tr.isConnected() && !writeLockedTick) {
                    int cleared = 0;
                    for (int i = 0; i < diag::kEcuCount; ++i)
                        if (diag::udsClearDtcs(tr, diag::kEcus[i].addr)) ++cleared;
                    if (cleared > 0) {
                        lastDtcCount = 0;
                        lastDtcTop.clear();
                        lastDtcLines.clear();
                    }
                    printf("[nbt_live_data] iDrive clear trigger: cleared %d ECU(s)\n", cleared);
                    fflush(stdout);
                }
            }
            if (tr.isConnected()) {
                lastMetrics = diag::readLiveMetrics(tr, "all");
            } else {
                lastMetrics.clear();
            }
            diag::writeIdriveSummary(summaryPath, tr.isConnected(), tr.isSimulated(),
                                     lastDtcCount, lastMetrics, lastDtcTop, &lastDtcLines, writeLockedTick);

            char row[256];
            double rpm = 0, cool = 0, oil = 0, boost = 0, dpf = 0, egs = 0, batt = 0;
            for (size_t i = 0; i < lastMetrics.size(); ++i) {
                if (!lastMetrics[i].valid) continue;
                if (lastMetrics[i].key == "rpm") rpm = lastMetrics[i].value;
                else if (lastMetrics[i].key == "coolant") cool = lastMetrics[i].value;
                else if (lastMetrics[i].key == "oil_temp") oil = lastMetrics[i].value;
                else if (lastMetrics[i].key == "boost_act") boost = lastMetrics[i].value;
                else if (lastMetrics[i].key == "dpf_soot") dpf = lastMetrics[i].value;
                else if (lastMetrics[i].key == "egs_temp") egs = lastMetrics[i].value;
                else if (lastMetrics[i].key == "batt_v") batt = lastMetrics[i].value;
            }
            snprintf(row, sizeof(row), "%ld,%.0f,%.1f,%.1f,%.0f,%.1f,%.1f,%.2f\n",
                     (long)now, rpm, cool, oil, boost, dpf, egs, batt);
            csvLog.push_back(row);
            if (csvLog.size() > kMaxCsvRows) csvLog.pop_front();
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 250000;
        if (select(srv + 1, &rfds, 0, 0, &tv) <= 0) continue;

        int cli = accept(srv, 0, 0);
        if (cli < 0) continue;

        char reqBuf[2048];
        const ssize_t rn = recv(cli, reqBuf, sizeof(reqBuf) - 1, 0);
        if (rn <= 0) { close(cli); continue; }
        reqBuf[rn] = '\0';

        char method[16] = "", target[256] = "";
        sscanf(reqBuf, "%15s %255s", method, target);
        const std::string tStr(target);
        const std::string path = tStr.substr(0, tStr.find('?'));

        bool hasSpd = false;
        const double spd = tr.isSimulated() ? 0.0 : speedReader.readKmh(&hasSpd);
        const bool writeLocked = (!tr.isSimulated() && hasSpd && spd > 0.5);

        if (path == "/" || path == "/index.html") {
            sendHttp(cli, 200, "OK", "text/html; charset=utf-8", kIndexHtml);
        } else if (path == "/api/status") {
            char b[512];
            snprintf(b, sizeof(b),
                "{\"connected\":%s,\"simulated\":%s,\"mode\":%s,\"endpoint\":%s,"
                "\"uptime_s\":%ld,\"speed_kmh\":%.0f,\"write_locked\":%s,\"dtc_count\":%d}",
                tr.isConnected() ? "true" : "false",
                tr.isSimulated() ? "true" : "false",
                jsonEscape(tr.modeName()).c_str(),
                jsonEscape(tr.endpoint()).c_str(),
                (long)(now - startTime), spd,
                writeLocked ? "true" : "false",
                lastDtcCount);
            sendHttp(cli, 200, "OK", "application/json", b);
        } else if (path == "/api/live") {
            const std::string prof = queryParam(tStr, "profile");
            const std::vector<diag::LiveMetric> ms = diag::readLiveMetrics(tr, prof.empty() ? "all" : prof);
            std::string j = "{\"metrics\":[";
            for (size_t i = 0; i < ms.size(); ++i) {
                if (i > 0) j += ",";
                char item[320];
                snprintf(item, sizeof(item),
                    "{\"key\":%s,\"label\":%s,\"unit\":%s,\"group\":%s,"
                    "\"value\":%.3f,\"min\":%.1f,\"max\":%.1f,\"warn_hi\":%.1f,\"valid\":%s}",
                    jsonEscape(ms[i].key).c_str(), jsonEscape(ms[i].label).c_str(),
                    jsonEscape(ms[i].unit).c_str(), jsonEscape(ms[i].group).c_str(),
                    ms[i].value, ms[i].minVal, ms[i].maxVal, ms[i].warnHi,
                    ms[i].valid ? "true" : "false");
                j += item;
            }
            j += "]}";
            sendHttp(cli, 200, "OK", "application/json", j);
        } else if (path == "/api/scan") {
            std::vector<diag::DtcItem> all;
            runFullDtcScan(tr, all, lastDtcCount, lastDtcTop, lastDtcLines);
            diag::writeIdriveSummary(summaryPath, tr.isConnected(), tr.isSimulated(),
                                     lastDtcCount, lastMetrics, lastDtcTop, &lastDtcLines, writeLocked);
            std::string j = "{\"dtcs\":[";
            for (size_t i = 0; i < all.size(); ++i) {
                if (i > 0) j += ",";
                const diag::EcuDef* ed = diag::findEcu(all[i].ecu);
                char eh[8];
                snprintf(eh, sizeof(eh), "%02X", (unsigned)all[i].ecu);
                char item[512];
                snprintf(item, sizeof(item),
                    "{\"ecu_hex\":\"%s\",\"ecu_name\":%s,\"code\":%s,\"status\":%u,"
                    "\"active\":%s,\"stored\":%s,\"desc\":%s}",
                    eh, jsonEscape(ed ? ed->shortName : "ECU").c_str(),
                    jsonEscape(all[i].hexCode).c_str(), (unsigned)all[i].status,
                    all[i].active ? "true" : "false", all[i].stored ? "true" : "false",
                    jsonEscape(all[i].desc).c_str());
                j += item;
            }
            j += "]}";
            sendHttp(cli, 200, "OK", "application/json", j);
        } else if (path == "/api/clear") {
            if (writeLocked) {
                sendHttp(cli, 403, "Forbidden", "application/json",
                         "{\"ok\":false,\"message\":\"Zablokowane podczas jazdy (>0 km/h)!\"}");
            } else {
                const std::string ecuParam = queryParam(tStr, "ecu");
                int cleared = 0;
                if (ecuParam == "all" || ecuParam.empty()) {
                    for (int i = 0; i < diag::kEcuCount; ++i)
                        if (diag::udsClearDtcs(tr, diag::kEcus[i].addr)) ++cleared;
                } else {
                    const unsigned addr = (unsigned)strtoul(ecuParam.c_str(), 0, 16);
                    if (addr <= 0xFF && diag::udsClearDtcs(tr, (uint8_t)addr)) ++cleared;
                }
                if (cleared > 0) {
                    lastDtcCount = 0;
                    lastDtcTop.clear();
                    lastDtcLines.clear();
                    diag::writeIdriveSummary(summaryPath, tr.isConnected(), tr.isSimulated(),
                                             lastDtcCount, lastMetrics, lastDtcTop, &lastDtcLines, writeLocked);
                }
                char msg[128];
                snprintf(msg, sizeof(msg), "{\"ok\":%s,\"message\":\"Wyczyszczono sterownikow: %d\"}",
                         cleared > 0 ? "true" : "false", cleared);
                sendHttp(cli, 200, "OK", "application/json", msg);
            }
        } else if (path == "/api/routine") {
            if (writeLocked) {
                sendHttp(cli, 403, "Forbidden", "application/json",
                         "{\"ok\":false,\"message\":\"Procedury serwisowe zablokowane podczas jazdy!\"}");
            } else {
                const unsigned ecu = (unsigned)strtoul(queryParam(tStr, "ecu").c_str(), 0, 16);
                const unsigned rid = (unsigned)strtoul(queryParam(tStr, "id").c_str(), 0, 16);
                std::vector<uint8_t> out;
                const bool ok = (ecu <= 0xFF && rid <= 0xFFFF) &&
                                diag::udsStartRoutine(tr, (uint8_t)ecu, (uint16_t)rid, out);
                sendHttp(cli, 200, "OK", "application/json",
                         ok ? "{\"ok\":true,\"message\":\"Procedura przyjeta przez sterownik\"}"
                            : "{\"ok\":false,\"message\":\"Sterownik odrzucil procedure lub brak polaczenia\"}");
            }
        } else if (path == "/api/log.csv") {
            std::string csv = "timestamp,rpm,coolant_c,oil_c,boost_mbar,dpf_soot_g,egs_c,batt_v\n";
            for (size_t i = 0; i < csvLog.size(); ++i) csv += csvLog[i];
            sendHttp(cli, 200, "OK", "text/csv; charset=utf-8", csv);
        } else {
            sendHttp(cli, 404, "Not Found", "text/plain", "Not Found");
        }
        close(cli);
    }

    close(srv);
    return 0;
}
