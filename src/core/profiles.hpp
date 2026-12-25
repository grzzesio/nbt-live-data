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
inline void writeIdriveSummary(const std::string& path,
                               bool connected,
                               bool simulated,
                               int totalDtcs,
                               const std::vector<LiveMetric>& metrics,
                               const std::string& dtcTop = "") {
    if (path.empty()) return;
    double rpm = -1, coolant = -1, oil = -1, batt = -1, dpf = -1, egs = -1, boost = -1;
    for (size_t i = 0; i < metrics.size(); ++i) {
        if (!metrics[i].valid) continue;
        if (metrics[i].key == "rpm") rpm = metrics[i].value;
        else if (metrics[i].key == "coolant") coolant = metrics[i].value;
        else if (metrics[i].key == "oil_temp") oil = metrics[i].value;
        else if (metrics[i].key == "batt_v") batt = metrics[i].value;
        else if (metrics[i].key == "dpf_soot") dpf = metrics[i].value;
        else if (metrics[i].key == "egs_temp") egs = metrics[i].value;
        else if (metrics[i].key == "boost_act") boost = metrics[i].value;
    }
    const char* topStr = dtcTop.empty() ? "none" : dtcTop.c_str();
    char buf[512];
    const int n = snprintf(buf, sizeof(buf),
        "connected=%d\nsimulated=%d\ndtc_count=%d\ndtc_top=%s\nrpm=%.0f\ncoolant=%.1f\noil_temp=%.1f\n"
        "batt_v=%.2f\ndpf_soot=%.1f\negs_temp=%.1f\nboost_mbar=%.0f\n",
        connected ? 1 : 0, simulated ? 1 : 0, totalDtcs, topStr,
        rpm, coolant, oil, batt, dpf, egs, boost);
    if (n <= 0 || n >= (int)sizeof(buf)) return;
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return;
    const bool ok = fwrite(buf, 1, (size_t)n, f) == (size_t)n;
    if (fclose(f) == 0 && ok) rename(tmp.c_str(), path.c_str());
    else unlink(tmp.c_str());
}

} // namespace diag

#endif
