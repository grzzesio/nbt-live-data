#ifndef NBT_DIAG_CDS_READER_HPP
#define NBT_DIAG_CDS_READER_HPP

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

namespace diag {

// Cached vehicle speed reader from NBT CDS snapshot (/fs/ram3/nbt-aa-trip).
// Used for the hard safety lock: ClearDTC (0x14) and Service Routines (0x31) are blocked while moving.
class CdsSpeedReader {
public:
    CdsSpeedReader(const char* path = "/fs/ram3/nbt-aa-trip")
        : m_path(path), m_ino(0), m_mtime(0), m_size(-1), m_has(false), m_speed(0.0) {}

    double readKmh(bool* hasSpeed = 0) {
        if (hasSpeed) *hasSpeed = false;
        struct stat st;
        if (stat(m_path, &st) != 0 || time(0) - (long)st.st_mtime > 10) {
            return 0.0;
        }
        if (st.st_ino == m_ino && st.st_mtime == m_mtime && st.st_size == m_size) {
            if (hasSpeed) *hasSpeed = m_has;
            return m_speed;
        }
        m_ino = st.st_ino;
        m_mtime = st.st_mtime;
        m_size = st.st_size;
        m_has = false;
        m_speed = 0.0;

        FILE* f = fopen(m_path, "r");
        if (!f) return 0.0;
        char buf[2048];
        const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = '\0';

        for (const char* line = buf; line && *line; ) {
            const char* nl = strchr(line, '\n');
            if (strncmp(line, "driving.speedActual ", 20) == 0) {
                const char* p = strstr(line, "\"speedActual\":");
                double v = 0.0;
                if (p && (!nl || p < nl) && sscanf(p + 14, "%lf", &v) == 1 && v >= 0.0) {
                    m_has = true;
                    m_speed = v;
                }
                break;
            }
            line = nl ? (nl + 1) : 0;
        }
        if (hasSpeed) *hasSpeed = m_has;
        return m_speed;
    }

private:
    const char* m_path;
    ino_t m_ino;
    time_t m_mtime;
    off_t m_size;
    bool m_has;
    double m_speed;
};

} // namespace diag

#endif
