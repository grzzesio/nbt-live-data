#ifndef NBT_DIAG_DTC_DB_HPP
#define NBT_DIAG_DTC_DB_HPP

#include <stdint.h>
#include <stdio.h>
#include <string>

namespace diag {

struct EcuDef {
    uint8_t addr;
    const char* shortName;
    const char* namePl;
};

static const EcuDef kEcus[] = {
    { 0x12, "DME/DDE", "Silnik (DME/DDE)" },
    { 0x18, "EGS",     "Skrzynia biegow (EGS)" },
    { 0x19, "VTG",     "Naped xDrive (VTG)" },
    { 0x29, "DSC",     "Stabilizacja / ABS (DSC)" },
    { 0x40, "FEM/BDC", "Modul nadwozia (FEM/BDC)" },
    { 0x60, "KOMBI",   "Licznik / HUD (KOMBI)" },
    { 0x78, "IHKA",    "Klimatyzacja (IHKA)" },
    { 0x63, "HU_NBT",  "Jednostka glowna (NBT)" }
};
static const int kEcuCount = (int)(sizeof(kEcus) / sizeof(kEcus[0]));

inline const EcuDef* findEcu(uint8_t addr) {
    for (int i = 0; i < kEcuCount; ++i) {
        if (kEcus[i].addr == addr) return &kEcus[i];
    }
    return 0;
}

struct DtcEntry {
    uint32_t code;
    const char* descPl;
};

// Curated BMW F-series (N47/B47/N57/N20/B48/N55/B58 + EGS/VTG/DSC/FEM/KOMBI) DTC descriptions.
static const DtcEntry kDtcDb[] = {
    { 0x244C00u, "Regulacja cisnienia doladowania: za niskie cisnienie" },
    { 0x244D00u, "Regulacja cisnienia doladowania: za wysokie cisnienie" },
    { 0x245700u, "Filtr DPF: duze zapelnienie sadza (wymagana regeneracja)" },
    { 0x245800u, "Filtr DPF: przekroczony limit popiolu / zywotnosci" },
    { 0x255B00u, "Zawor EGR: odchyłka polozenia / zacinanie" },
    { 0x26CF00u, "Cisnienie paliwa na szynie Rail: za niskie przy rozruchu" },
    { 0x284E00u, "Sonda lambda przed katalizatorem: sygnal poza zakresem" },
    { 0x120308u, "Cisnienie doladowania za niskie (benzyna)" },
    { 0x130F20u, "VANOS wydechowy: przesuniecie faz rozrzadu" },
    { 0x140010u, "Wypadanie zaplonu wykryte na wielu cylindrach" },
    { 0x140110u, "Wypadanie zaplonu: cylinder 1" },
    { 0x140210u, "Wypadanie zaplonu: cylinder 2" },
    { 0x1F0510u, "System rozruchu: chwilowy spadek napiecia" },
    { 0x420641u, "Skrzynia EGS: adaptacja sprzegla poza zakresem" },
    { 0x440102u, "VTG xDrive: zuzycie oleju w skrzynce rozdzielczej" },
    { 0x44011Bu, "VTG xDrive: kalibracja silownika nastawczego" },
    { 0x4809ABu, "DSC: podnapiecie zasilania sterownika" },
    { 0x801C20u, "FEM/BDC: centralna pamiec bledow pelna" },
    { 0x8040B9u, "FEM/BDC: slaby stan naladowania akumulatora (IBS)" },
    { 0xB7F668u, "KOMBI: zegar systemowy zostal zresetowany" },
    { 0xE12C1Cu, "KOMBI: brak komunikacji z modulem asystenta" },
    { 0x801222u, "IHKA: kompresor klimatyzacji wylaczony (zabezpieczenie)" },
    { 0xB7F8C3u, "HU_NBT: chwilowy zanik sygnalu anteny GPS" }
};
static const int kDtcDbCount = (int)(sizeof(kDtcDb) / sizeof(kDtcDb[0]));

inline std::string dtcHex(uint32_t code) {
    char b[16];
    snprintf(b, sizeof(b), "%06X", (unsigned)(code & 0xFFFFFFu));
    return std::string(b);
}

inline std::string dtcLookupPl(uint32_t code) {
    const uint32_t c = code & 0xFFFFFFu;
    for (int i = 0; i < kDtcDbCount; ++i) {
        if (kDtcDb[i].code == c) return std::string(kDtcDb[i].descPl);
    }
    return "Kod BMW 0x" + dtcHex(c) + " (brak opisu w bazie lokalnej)";
}

} // namespace diag

#endif
