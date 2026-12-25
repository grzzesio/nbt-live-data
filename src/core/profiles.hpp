#ifndef NBT_DIAG_PROFILES_HPP
#define NBT_DIAG_PROFILES_HPP

#include "hsfz_uds.hpp"
#include <stdio.h>
#include <string>
#include <vector>

namespace diag {

struct MetricSpec {
    uint8_t ecu;
    uint16_t did;
    const char* key;
    const char* label;
    const char* unit;
    const char* group;
    double scale;
    double offset;
    double minVal;
    double maxVal;
    double warnHi;
};

static const MetricSpec kMetrics[] = {
    // Universal
    { 0x12, 0xF40Cu, "rpm",         "Obroty silnika",         "rpm",   "universal",  1.0,    0.0,    0.0, 6500.0, 5500.0 },
    { 0x12, 0xF405u, "coolant",     "Temp. plynu chlodz.",    "C",     "universal",  0.1,    0.0,    0.0,  125.0,  108.0 },
    { 0x12, 0x5801u, "oil_temp",    "Temp. oleju silnika",    "C",     "universal",  0.1,    0.0,    0.0,  140.0,  120.0 },
    { 0x12, 0x5802u, "boost_act",   "Doladowanie rzeczywiste","mbar",  "universal",  1.0,    0.0,  800.0, 2800.0, 2600.0 },
    { 0x12, 0x5803u, "boost_tgt",   "Doladowanie zadane",     "mbar",  "universal",  1.0,    0.0,  800.0, 2800.0,    0.0 },
    { 0x12, 0x5804u, "torque",      "Moment obrotowy",        "Nm",    "universal",  1.0,    0.0,    0.0,  700.0,    0.0 },
    // Diesel (N47/B47/N57)
    { 0x12, 0x5810u, "dpf_soot",    "DPF: masa sadzy",        "g",     "diesel",     0.1,    0.0,    0.0,   60.0,   30.0 },
    { 0x12, 0x5811u, "dpf_ash",     "DPF: masa popiolu",      "g",     "diesel",     0.1,    0.0,    0.0,   60.0,   45.0 },
    { 0x12, 0x5812u, "egt",         "Temp. spalin przed DPF", "C",     "diesel",     0.1,    0.0,    0.0,  750.0,  650.0 },
    { 0x12, 0x5813u, "dpf_dist",    "Dystans od wypalania",   "km",    "diesel",     1.0,    0.0,    0.0, 1200.0,  800.0 },
    { 0x12, 0x5814u, "inj1_corr",   "Korekta wtrysku #1",     "mg",    "diesel",     0.01,  -1.0,   -3.0,    3.0,    1.8 },
    // Gasoline (N20/B48/N55/B58)
    { 0x12, 0x5820u, "stft",        "Korekta paliwa STFT",    "%",     "gasoline",   0.1,  -10.0,  -25.0,   25.0,   12.0 },
    { 0x12, 0x5821u, "ltft",        "Korekta paliwa LTFT",    "%",     "gasoline",   0.1,  -10.0,  -25.0,   25.0,   10.0 },
    { 0x12, 0x5822u, "misfire",     "Wypadanie zaplonu",      "cnt",   "gasoline",   1.0,    0.0,    0.0,   50.0,    1.0 },
    // Drivetrain (EGS + xDrive VTG)
    { 0x18, 0x5830u, "egs_temp",    "Temp. oleju skrzyni EGS","C",     "drivetrain", 0.1,    0.0,    0.0,  130.0,  110.0 },
    { 0x19, 0x5840u, "vtg_temp",    "Temp. skrzynki xDrive",  "C",     "drivetrain", 0.1,    0.0,    0.0,  130.0,  105.0 },
    { 0x19, 0x5841u, "vtg_wear",    "Zuzycie oleju xDrive",   "%",     "drivetrain", 1.0,    0.0,    0.0,  100.0,   80.0 },
    // Power / IBS
    { 0x40, 0x5850u, "batt_v",      "Napiecie akumulatora",   "V",     "power",      0.01,   0.0,   10.0,   16.0,   15.2 },
    { 0x40, 0x5851u, "batt_soc",    "Naladowanie aku (SOC)",  "%",     "power",      1.0,    0.0,    0.0,  100.0,    0.0 },
    { 0x40, 0x5852u, "batt_soh",    "Kondycja aku (SOH)",     "%",     "power",      1.0,    0.0,    0.0,  100.0,    0.0 }
};
static const int kMetricCount = (int)(sizeof(kMetrics) / sizeof(kMetrics[0]));

inline bool profileMatches(const std::string& profile, const char* group) {
    if (profile.empty() || profile == "all") return true;
    if (profile == "universal") return std::string(group) == "universal" || std::string(group) == "power";
    return profile == group || std::string(group) == "universal";
}

inline std::vector<LiveMetric> readLiveMetrics(ITransport& tr, const std::string& profile) {
    std::vector<LiveMetric> out;
    std::vector<uint8_t> raw;
    const bool online = tr.isConnected();
    for (int i = 0; i < kMetricCount; ++i) {
        const MetricSpec& s = kMetrics[i];
        if (!profileMatches(profile, s.group)) continue;
        LiveMetric m;
        m.key = s.key;
        m.label = s.label;
        m.unit = s.unit;
        m.group = s.group;
        m.minVal = s.minVal;
        m.maxVal = s.maxVal;
        m.warnHi = s.warnHi;
        if (online && udsReadDid(tr, s.ecu, s.did, raw, 250) && raw.size() >= 2) {
            const int u16 = ((int)raw[0] << 8) | (int)raw[1];
            m.value = (double)u16 * s.scale + s.offset;
            m.valid = true;
        }
        out.push_back(m);
    }
    return out;
}

// Atomic summary file for the isolated iDrive HMI plugin (zero UDS/socket code inside HMI!).
// Writes all 20 live metrics + top 4 DTC lines + write_locked flag atomically via .tmp + rename.
inline void writeIdriveSummary(const std::string& path,
                               bool connected,
                               bool simulated,
                               int totalDtcs,
                               const std::vector<LiveMetric>& metrics,
                               const std::string& dtcTop = "",
                               const std::vector<std::string>* dtcLines = 0,
                               bool writeLocked = false) {
    if (path.empty()) return;
    const char* topStr = dtcTop.empty() ? "none" : dtcTop.c_str();
    std::string out;
    char hdr[256];
    snprintf(hdr, sizeof(hdr),
        "connected=%d\nsimulated=%d\nwrite_locked=%d\ndtc_count=%d\ndtc_top=%s\n",
        connected ? 1 : 0, simulated ? 1 : 0, writeLocked ? 1 : 0, totalDtcs, topStr);
    out += hdr;

    for (size_t i = 0; i < 4; ++i) {
        char dline[96];
        const char* txt = (dtcLines && i < dtcLines->size()) ? (*dtcLines)[i].c_str() : "";
        snprintf(dline, sizeof(dline), "dtc_%u=%s\n", (unsigned)i, txt);
        out += dline;
    }

    for (int i = 0; i < kMetricCount; ++i) {
        const char* key = kMetrics[i].key;
        bool found = false;
        double val = 0.0;
        for (size_t j = 0; j < metrics.size(); ++j) {
            if (metrics[j].valid && metrics[j].key == key) {
                found = true;
                val = metrics[j].value;
                break;
            }
        }
        char line[96];
        if (!found) {
            snprintf(line, sizeof(line), "%s=--\n", key);
        } else if (kMetrics[i].scale >= 1.0) {
            snprintf(line, sizeof(line), "%s=%.0f\n", key, val);
        } else if (kMetrics[i].scale >= 0.09) {
            snprintf(line, sizeof(line), "%s=%.1f\n", key, val);
        } else {
            snprintf(line, sizeof(line), "%s=%.2f\n", key, val);
        }
        out += line;
    }

    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return;
    const bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    if (fclose(f) == 0 && ok) rename(tmp.c_str(), path.c_str());
    else unlink(tmp.c_str());
}

} // namespace diag

#endif
