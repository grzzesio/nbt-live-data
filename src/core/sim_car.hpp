#ifndef NBT_DIAG_SIM_CAR_HPP
#define NBT_DIAG_SIM_CAR_HPP

#include "transport.hpp"
#include <math.h>
#include <time.h>

namespace diag {

// Virtual BMW F-series car for --sim mode (host macOS/Linux/Windows & BMW-NBT-Emulator).
// Speaks real binary UDS frames for all 8 ECUs without touching any production HSFZ code path.
class SimTransport : public ITransport {
public:
    SimTransport() : m_startTime(time(0)), m_dpfRegenActive(false) {
        resetDtcs();
    }

    virtual bool isSimulated() const { return true; }
    virtual std::string modeName() const { return "SIMULATOR (BMW F-Series Emulator)"; }
    virtual std::string endpoint() const { return "sim://bmw-f30-nbt"; }
    virtual bool ensureConnected() { return true; }
    virtual bool isConnected() const { return true; }
    virtual void disconnect() {}

    void resetDtcs() {
        m_dtcs.clear();
        addDtc(0x12, 0x245700u, 0x2F); // DPF soot high (active + stored)
        addDtc(0x12, 0x255B00u, 0x28); // EGR deviation (stored)
        addDtc(0x19, 0x440102u, 0x28); // VTG xDrive oil wear (stored)
        addDtc(0x40, 0x8040B9u, 0x2C); // FEM/BDC IBS battery low (stored)
        addDtc(0x60, 0xB7F668u, 0x28); // KOMBI clock reset (stored)
    }

    virtual bool sendUds(uint8_t targetEcu,
                         const std::vector<uint8_t>& req,
                         std::vector<uint8_t>& resp,
                         int /*timeoutMs*/) {
        resp.clear();
        if (req.empty()) return false;
        const uint8_t sid = req[0];
        const double t = (double)(time(0) - m_startTime);

        if (sid == 0x3E) { // TesterPresent
            resp.push_back(0x7E);
            resp.push_back(0x00);
            return true;
        }
        if (sid == 0x19 && req.size() >= 3 && req[1] == 0x02) { // ReadDTCInformation
            resp.push_back(0x59);
            resp.push_back(0x02);
            resp.push_back(0xFF);
            for (size_t i = 0; i < m_dtcs.size(); ++i) {
                if (m_dtcs[i].ecu != targetEcu) continue;
                resp.push_back((uint8_t)((m_dtcs[i].code >> 16) & 0xFF));
                resp.push_back((uint8_t)((m_dtcs[i].code >> 8) & 0xFF));
                resp.push_back((uint8_t)(m_dtcs[i].code & 0xFF));
                resp.push_back(m_dtcs[i].status);
            }
            return true;
        }
        if (sid == 0x14 && req.size() >= 4) { // ClearDiagnosticInformation
            std::vector<SimDtc> kept;
            for (size_t i = 0; i < m_dtcs.size(); ++i) {
                if (m_dtcs[i].ecu != targetEcu) kept.push_back(m_dtcs[i]);
            }
            m_dtcs = kept;
            resp.push_back(0x54);
            return true;
        }
        if (sid == 0x22 && req.size() >= 3) { // ReadDataByIdentifier
            const uint16_t did = ((uint16_t)req[1] << 8) | (uint16_t)req[2];
            resp.push_back(0x62);
            resp.push_back(req[1]);
            resp.push_back(req[2]);
            // Encode scaled signed/unsigned 16-bit live values (big-endian) for clean UDS round-trip
            const double wave = sin(t * 0.45);
            const double wave2 = cos(t * 0.25);
            int val = 0;
            if (targetEcu == 0x12) {
                switch (did) {
                    case 0xF40Cu: val = (int)(820 + 1450 * (0.5 + 0.5 * wave)); break;     // RPM (rpm)
                    case 0xF405u: val = (int)(885 + 25 * wave2); break;                    // Coolant (0.1 C)
                    case 0x5801u: val = (int)(945 + 35 * wave2); break;                    // Oil temp (0.1 C)
                    case 0x5802u: val = (int)(1040 + 820 * (0.5 + 0.5 * wave)); break;     // Boost actual (mbar abs)
                    case 0x5803u: val = (int)(1050 + 840 * (0.5 + 0.5 * wave)); break;     // Boost target (mbar abs)
                    case 0x5804u: val = (int)(120 + 280 * (0.5 + 0.5 * wave)); break;      // Torque (Nm)
                    case 0x5810u: val = m_dpfRegenActive ? 145 : (int)(312 + 4 * wave2); break; // DPF soot (0.1 g)
                    case 0x5811u: val = 186; break;                                        // DPF ash (0.1 g)
                    case 0x5812u: val = m_dpfRegenActive ? 5950 : (int)(2850 + 350 * wave); break; // EGT (0.1 C)
                    case 0x5813u: val = 412; break;                                        // Dist since regen (km)
                    case 0x5814u: val = (int)(100 + 22 * wave); break;                     // Inj #1 corr (offset +100 -> 0.01 mg/str)
                    case 0x5820u: val = (int)(100 + 18 * wave2); break;                    // STFT (offset +100 -> 0.1 %)
                    case 0x5821u: val = 104; break;                                        // LTFT (offset +100 -> 0.1 %)
                    case 0x5822u: val = 0; break;                                          // Misfire count
                    default: resp.clear(); resp.push_back(0x7F); resp.push_back(0x22); resp.push_back(0x31); return true;
                }
            } else if (targetEcu == 0x18 && did == 0x5830u) {
                val = (int)(740 + 20 * wave2);                                             // EGS oil temp (0.1 C)
            } else if (targetEcu == 0x19 && did == 0x5840u) {
                val = (int)(620 + 15 * wave2);                                             // VTG xDrive temp (0.1 C)
            } else if (targetEcu == 0x19 && did == 0x5841u) {
                val = 34;                                                                  // VTG wear (%)
            } else if (targetEcu == 0x40 && did == 0x5850u) {
                val = (int)(1435 + 12 * wave2);                                            // Battery voltage (0.01 V)
            } else if (targetEcu == 0x40 && did == 0x5851u) {
                val = 84;                                                                  // Battery SOC (%)
            } else if (targetEcu == 0x40 && did == 0x5852u) {
                val = 91;                                                                  // Battery SOH (%)
            } else {
                resp.clear();
                resp.push_back(0x7F); resp.push_back(0x22); resp.push_back(0x31);
                return true;
            }
            resp.push_back((uint8_t)((val >> 8) & 0xFF));
            resp.push_back((uint8_t)(val & 0xFF));
            return true;
        }
        if (sid == 0x31 && req.size() >= 4 && req[1] == 0x01) { // RoutineControl
            const uint16_t rid = ((uint16_t)req[2] << 8) | (uint16_t)req[3];
            if (targetEcu == 0x12 && rid == 0xAB01u) m_dpfRegenActive = true;
            resp.push_back(0x71);
            resp.push_back(0x01);
            resp.push_back(req[2]);
            resp.push_back(req[3]);
            resp.push_back(0x00); // OK
            return true;
        }
        resp.push_back(0x7F);
        resp.push_back(sid);
        resp.push_back(0x11);
        return true;
    }

private:
    struct SimDtc { uint8_t ecu; uint32_t code; uint8_t status; };
    void addDtc(uint8_t ecu, uint32_t code, uint8_t st) {
        SimDtc d; d.ecu = ecu; d.code = code; d.status = st;
        m_dtcs.push_back(d);
    }
    time_t m_startTime;
    bool m_dpfRegenActive;
    std::vector<SimDtc> m_dtcs;
};

} // namespace diag

#endif
