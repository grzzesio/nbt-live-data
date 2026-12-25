#ifndef NBT_DIAG_HSFZ_UDS_HPP
#define NBT_DIAG_HSFZ_UDS_HPP

#include "transport.hpp"
#include "dtc_db.hpp"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

namespace diag {

// BMW HSFZ (High-Speed Fahrzeugzugang) over TCP port 6801 (ENET / NBT internal OABR -> ZGW/FEM).
// Frame format: [4B big-endian payload_len][2B type: 0x0001=DIAG_DATA, 0x0002=ACK][1B src 0xF4][1B dst ECU][UDS...]
class HsfzTcpTransport : public ITransport {
public:
    HsfzTcpTransport(const std::string& host, int port = 6801)
        : m_host(host), m_port(port), m_fd(-1), m_testerAddr(0xF4) {}

    virtual ~HsfzTcpTransport() { disconnect(); }
    virtual bool isSimulated() const { return false; }
    virtual std::string modeName() const { return "BMW HSFZ/UDS (Live)"; }
    virtual std::string endpoint() const {
        char b[64];
        snprintf(b, sizeof(b), "%s:%d", m_activeHost.empty() ? m_host.c_str() : m_activeHost.c_str(), m_port);
        return std::string(b);
    }
    virtual bool isConnected() const { return m_fd >= 0; }

    virtual void disconnect() {
        if (m_fd >= 0) {
            close(m_fd);
            m_fd = -1;
        }
    }

    virtual bool ensureConnected() {
        if (m_fd >= 0) return true;
        if (!m_host.empty() && m_host != "auto") {
            if (connectTo(m_host, 600)) { m_activeHost = m_host; return true; }
            return false;
        }
        // Auto-probe common BMW F-series ZGW / FEM / NBT gateway addresses
        static const char* const kCandidates[] = {
            "169.254.199.98", "169.254.199.99", "169.254.199.1", "169.254.250.250", "127.0.0.1"
        };
        for (size_t i = 0; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
            if (connectTo(kCandidates[i], 350)) {
                m_activeHost = kCandidates[i];
                return true;
            }
        }
        return false;
    }

    virtual bool sendUds(uint8_t targetEcu,
                         const std::vector<uint8_t>& req,
                         std::vector<uint8_t>& resp,
                         int timeoutMs) {
        resp.clear();
        if (req.empty() || !ensureConnected()) return false;

        // Build HSFZ DIAG_DATA frame (type 0x0001)
        const uint32_t payloadLen = (uint32_t)(2 + req.size());
        std::vector<uint8_t> frame;
        frame.reserve(6 + payloadLen);
        frame.push_back((uint8_t)((payloadLen >> 24) & 0xFF));
        frame.push_back((uint8_t)((payloadLen >> 16) & 0xFF));
        frame.push_back((uint8_t)((payloadLen >> 8) & 0xFF));
        frame.push_back((uint8_t)(payloadLen & 0xFF));
        frame.push_back(0x00);
        frame.push_back(0x01); // DIAG_DATA
        frame.push_back(m_testerAddr);
        frame.push_back(targetEcu);
        frame.insert(frame.end(), req.begin(), req.end());

        if (!writeAll(&frame[0], frame.size(), timeoutMs)) {
            disconnect();
            return false;
        }

        // Wait for matching HSFZ DIAG_DATA response (skipping ACK 0x0002 and NRC 0x78 ResponsePending)
        const int maxTries = 8;
        for (int tries = 0; tries < maxTries; ++tries) {
            uint8_t hdr[6];
            if (!readExact(hdr, 6, timeoutMs)) {
                disconnect();
                return false;
            }
            const uint32_t plen = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16) |
                                  ((uint32_t)hdr[2] << 8) | (uint32_t)hdr[3];
            const uint16_t ftype = ((uint16_t)hdr[4] << 8) | (uint16_t)hdr[5];
            if (plen > 65536u) {
                disconnect();
                return false;
            }
            std::vector<uint8_t> body(plen);
            if (plen > 0 && !readExact(&body[0], plen, timeoutMs)) {
                disconnect();
                return false;
            }
            if (ftype == 0x0002) continue; // HSFZ ACK
            if (ftype != 0x0001 || plen < 3) continue;
            const uint8_t src = body[0];
            const uint8_t dst = body[1];
            if (src != targetEcu || dst != m_testerAddr) continue;

            // Check for UDS 0x7F <sid> 0x78 (ResponsePending)
            if (plen >= 5 && body[2] == 0x7F && body[3] == req[0] && body[4] == 0x78) {
                continue;
            }
            resp.assign(body.begin() + 2, body.end());
            return true;
        }
        return false;
    }

private:
    bool connectTo(const std::string& ip, int timeoutMs) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return false;
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons((uint16_t)m_port);
        if (inet_pton(AF_INET, ip.c_str(), &sa.sin_addr) != 1) {
            close(fd);
            return false;
        }

        int rc = connect(fd, (struct sockaddr*)&sa, sizeof(sa));
        if (rc < 0 && errno != EINPROGRESS) {
            close(fd);
            return false;
        }
        if (rc < 0) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            struct timeval tv;
            tv.tv_sec = timeoutMs / 1000;
            tv.tv_usec = (timeoutMs % 1000) * 1000;
            if (select(fd + 1, 0, &wfds, 0, &tv) <= 0) {
                close(fd);
                return false;
            }
            int err = 0;
            socklen_t elen = sizeof(err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) {
                close(fd);
                return false;
            }
        }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        m_fd = fd;
        return true;
    }

    bool writeAll(const uint8_t* data, size_t len, int timeoutMs) {
        size_t sent = 0;
        while (sent < len) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(m_fd, &wfds);
            struct timeval tv;
            tv.tv_sec = timeoutMs / 1000;
            tv.tv_usec = (timeoutMs % 1000) * 1000;
            if (select(m_fd + 1, 0, &wfds, 0, &tv) <= 0) return false;
            ssize_t w = send(m_fd, (const char*)(data + sent), len - sent, 0);
            if (w <= 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
                return false;
            }
            sent += (size_t)w;
        }
        return true;
    }

    bool readExact(uint8_t* dst, size_t len, int timeoutMs) {
        size_t got = 0;
        while (got < len) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(m_fd, &rfds);
            struct timeval tv;
            tv.tv_sec = timeoutMs / 1000;
            tv.tv_usec = (timeoutMs % 1000) * 1000;
            if (select(m_fd + 1, &rfds, 0, 0, &tv) <= 0) return false;
            ssize_t r = recv(m_fd, (char*)(dst + got), len - got, 0);
            if (r <= 0) {
                if (r < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
                return false;
            }
            got += (size_t)r;
        }
        return true;
    }

    std::string m_host;
    std::string m_activeHost;
    int m_port;
    int m_fd;
    uint8_t m_testerAddr;
};

// High-level UDS service helpers shared by BOTH real HSFZ and SimTransport.
inline bool udsReadDtcs(ITransport& tr, uint8_t ecu, std::vector<DtcItem>& out, int timeoutMs = 450) {
    std::vector<uint8_t> req(3), resp;
    req[0] = 0x19; req[1] = 0x02; req[2] = 0xFF; // ReadDTCInformation: reportDTCByStatusMask
    if (!tr.sendUds(ecu, req, resp, timeoutMs)) return false;
    if (resp.size() < 3 || resp[0] != 0x59 || resp[1] != 0x02) return false;
    for (size_t i = 3; i + 3 < resp.size(); i += 4) {
        const uint32_t code = ((uint32_t)resp[i] << 16) | ((uint32_t)resp[i + 1] << 8) | (uint32_t)resp[i + 2];
        const uint8_t st = resp[i + 3];
        if (code == 0) continue;
        DtcItem it;
        it.ecu = ecu;
        it.code = code;
        it.status = st;
        it.active = (st & 0x05) != 0;
        it.stored = (st & 0x08) != 0;
        it.hexCode = dtcHex(code);
        it.desc = dtcLookupPl(code);
        out.push_back(it);
    }
    return true;
}

inline bool udsClearDtcs(ITransport& tr, uint8_t ecu, int timeoutMs = 700) {
    std::vector<uint8_t> req(4), resp;
    req[0] = 0x14; req[1] = 0xFF; req[2] = 0xFF; req[3] = 0xFF;
    if (!tr.sendUds(ecu, req, resp, timeoutMs)) return false;
    return !resp.empty() && resp[0] == 0x54;
}

inline bool udsReadDid(ITransport& tr, uint8_t ecu, uint16_t did, std::vector<uint8_t>& dataOut, int timeoutMs = 350) {
    dataOut.clear();
    std::vector<uint8_t> req(3), resp;
    req[0] = 0x22; req[1] = (uint8_t)(did >> 8); req[2] = (uint8_t)(did & 0xFF);
    if (!tr.sendUds(ecu, req, resp, timeoutMs)) return false;
    if (resp.size() < 3 || resp[0] != 0x62 || resp[1] != req[1] || resp[2] != req[2]) return false;
    dataOut.assign(resp.begin() + 3, resp.end());
    return true;
}

inline bool udsStartRoutine(ITransport& tr, uint8_t ecu, uint16_t routineId, std::vector<uint8_t>& out, int timeoutMs = 900) {
    out.clear();
    std::vector<uint8_t> req(4), resp;
    req[0] = 0x31; req[1] = 0x01; req[2] = (uint8_t)(routineId >> 8); req[3] = (uint8_t)(routineId & 0xFF);
    if (!tr.sendUds(ecu, req, resp, timeoutMs)) return false;
    if (resp.size() < 4 || resp[0] != 0x71 || resp[1] != 0x01) return false;
    out.assign(resp.begin() + 4, resp.end());
    return true;
}

} // namespace diag

#endif
