#ifndef NBT_DIAG_TRANSPORT_HPP
#define NBT_DIAG_TRANSPORT_HPP

#include <stdint.h>
#include <string>
#include <vector>

namespace diag {

struct DtcItem {
    uint8_t ecu;
    uint32_t code;       // 24-bit BMW/UDS DTC
    uint8_t status;      // UDS DTC status mask
    bool active;         // bit 0 (testFailed) or bit 2 (pending)
    bool stored;         // bit 3 (confirmedDTC)
    std::string hexCode; // e.g. "244C00"
    std::string desc;    // Polish description
};

struct LiveMetric {
    std::string key;
    std::string label;
    std::string unit;
    std::string group;   // "universal", "diesel", "gasoline", "drivetrain", "power"
    double value;
    double minVal;
    double maxVal;
    double warnHi;       // > 0 triggers warning highlight
    bool valid;
    LiveMetric() : value(0.0), minVal(0.0), maxVal(100.0), warnHi(0.0), valid(false) {}
};

// Abstract diagnostic transport: real BMW HSFZ/UDS TCP 6801 vs virtual simulator (--sim).
class ITransport {
public:
    virtual ~ITransport() {}
    virtual bool isSimulated() const = 0;
    virtual std::string modeName() const = 0;
    virtual std::string endpoint() const = 0;
    virtual bool ensureConnected() = 0;
    virtual bool isConnected() const = 0;
    virtual void disconnect() = 0;

    // Sends a raw UDS request payload to targetEcu (e.g. 0x12 DME/DDE) and returns raw UDS response payload.
    // Returns true on valid positive/negative UDS response, false on timeout/transport failure.
    virtual bool sendUds(uint8_t targetEcu,
                         const std::vector<uint8_t>& req,
                         std::vector<uint8_t>& resp,
                         int timeoutMs) = 0;
};

} // namespace diag

#endif
