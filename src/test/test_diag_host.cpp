#include "core/cds_reader.hpp"
#include "core/dtc_db.hpp"
#include "core/hsfz_uds.hpp"
#include "core/profiles.hpp"
#include "core/sim_car.hpp"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main() {
    diag::SimTransport sim;
    assert(sim.isSimulated());
    assert(sim.ensureConnected());

    // 1. Scan all 8 ECUs in virtual BMW
    std::vector<diag::DtcItem> dtcs;
    for (int i = 0; i < diag::kEcuCount; ++i) {
        assert(diag::udsReadDtcs(sim, diag::kEcus[i].addr, dtcs));
    }
    assert(dtcs.size() == 5);
    assert(dtcs[0].hexCode == "245700");

    // 2. Clear DTC on DME/DDE (0x12) and verify remaining
    assert(diag::udsClearDtcs(sim, 0x12));
    dtcs.clear();
    for (int i = 0; i < diag::kEcuCount; ++i) {
        assert(diag::udsReadDtcs(sim, diag::kEcus[i].addr, dtcs));
    }
    assert(dtcs.size() == 3);

    // 3. Read Live Data across all profiles (Universal, Diesel, Gasoline, Drivetrain, Power)
    const std::vector<diag::LiveMetric> ms = diag::readLiveMetrics(sim, "all");
    assert((int)ms.size() == diag::kMetricCount);
    for (size_t i = 0; i < ms.size(); ++i) {
        assert(ms[i].valid);
    }

    // 4. Test DPF regeneration routine (0x31 0x01 AB01)
    std::vector<uint8_t> rout;
    assert(diag::udsStartRoutine(sim, 0x12, 0xAB01u, rout));
    assert(rout.size() == 1 && rout[0] == 0x00);

    // 5. Verify atomic summary file for isolated iDrive HMI plugin (all 20 metrics + DTC lines)
    const char* sumPath = "/tmp/test_nbt_diag_summary";
    const char* sumTmpPath = "/tmp/test_nbt_diag_summary.tmp";
    std::vector<std::string> dlines;
    dlines.push_back("DME 245700: DPF sadza");
    diag::writeIdriveSummary(sumPath, true, true, (int)dtcs.size(), ms, "245700, 480A11", &dlines, false);
    assert(access(sumTmpPath, F_OK) != 0);
    FILE* f = fopen(sumPath, "r");
    assert(f != 0);
    char buf[1536];
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    assert(strstr(buf, "connected=1") != 0);
    assert(strstr(buf, "dtc_count=3") != 0);
    assert(strstr(buf, "dtc_0=DME 245700: DPF sadza") != 0);
    assert(strstr(buf, "rpm=") != 0);
    assert(strstr(buf, "coolant=") != 0);
    assert(strstr(buf, "oil_temp=") != 0);
    assert(strstr(buf, "boost_act=") != 0);
    assert(strstr(buf, "boost_tgt=") != 0);
    assert(strstr(buf, "torque=") != 0);
    assert(strstr(buf, "dpf_soot=") != 0);
    assert(strstr(buf, "dpf_ash=") != 0);
    assert(strstr(buf, "egt=") != 0);
    assert(strstr(buf, "egs_temp=") != 0);
    assert(strstr(buf, "vtg_temp=") != 0);
    assert(strstr(buf, "batt_v=") != 0);
    assert(strstr(buf, "batt_soc=") != 0);
    assert(strstr(buf, "batt_soh=") != 0);
    unlink(sumPath);

    // 6. Verify CDS speed reader cache & parsing
    const char* cdsPath = "/tmp/test_nbt_diag_cds";
    FILE* cf = fopen(cdsPath, "w");
    assert(cf != 0);
    fputs("driving.speedActual {\"speedActual\":84.5}\n", cf);
    fclose(cf);
    diag::CdsSpeedReader sr(cdsPath);
    bool has = false;
    const double spd = sr.readKmh(&has);
    assert(has && spd > 84.0 && spd < 85.0);
    unlink(cdsPath);

    printf("test_diag_host: all checks passed (%d metrics, %d ECUs)\n", diag::kMetricCount, diag::kEcuCount);
    return 0;
}
