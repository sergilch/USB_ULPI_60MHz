// ports.cpp - list_ports() (C1 / C11): COM ports with VID:PID, adapter type and USB
// location from SetupAPI.  Kept apart from bench.cpp so that <windows.h> and its
// macros (near, far, IN, OUT, ...) do not reach the rest of the bench code.
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "afe/bench.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winreg.h>
#include <setupapi.h>
#include <initguid.h>   // GUID_DEVCLASS_PORTS is defined in this file
#include <devguid.h>
#pragma comment(lib, "setupapi.lib")
#endif

namespace afe {

// ====================================================================== C1 / C11
std::vector<PortInfo> list_ports() {
    std::vector<PortInfo> out;
#ifdef _WIN32
    HDEVINFO h = SetupDiGetClassDevsA(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (h == INVALID_HANDLE_VALUE) return out;
    SP_DEVINFO_DATA d{};
    d.cbSize = sizeof d;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(h, i, &d); ++i) {
        PortInfo p;
        HKEY k = SetupDiOpenDevRegKey(h, &d, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (k != INVALID_HANDLE_VALUE) {
            char name[64];
            DWORD n = sizeof name, type = 0;
            if (RegQueryValueExA(k, "PortName", nullptr, &type, reinterpret_cast<BYTE*>(name), &n) == ERROR_SUCCESS)
                p.device.assign(name, strnlen(name, sizeof name));
            RegCloseKey(k);
        }
        if (p.device.rfind("COM", 0) != 0) continue;
        char buf[512];
        if (SetupDiGetDeviceRegistryPropertyA(h, &d, SPDRP_FRIENDLYNAME, nullptr, reinterpret_cast<BYTE*>(buf), sizeof buf, nullptr))
            p.description = buf;
        if (SetupDiGetDeviceRegistryPropertyA(h, &d, SPDRP_LOCATION_PATHS, nullptr, reinterpret_cast<BYTE*>(buf), sizeof buf, nullptr))
            p.location = buf;   // first string of the multi-sz
        char id[512];
        if (SetupDiGetDeviceInstanceIdA(h, &d, id, sizeof id, nullptr)) {
            std::string s(id);
            auto vp = s.find("VID_"), pp = s.find("PID_");
            if (vp != std::string::npos) p.vid = static_cast<int>(std::strtol(s.substr(vp + 4, 4).c_str(), nullptr, 16));
            if (pp != std::string::npos) p.pid = static_cast<int>(std::strtol(s.substr(pp + 4, 4).c_str(), nullptr, 16));
            auto bs = s.rfind('\\');
            if (bs != std::string::npos && s.find('&', bs) == std::string::npos) p.serial = s.substr(bs + 1);
        }
        static const std::map<int, const char*> ADAPTERS = {{0x1A86, "CH340"}, {0x0403, "FTDI"}, {0x10C4, "CP210x"},
                                                           {0x067B, "PL2303"}};
        auto a = ADAPTERS.find(p.vid);
        p.adapter = p.vid ? (a != ADAPTERS.end() ? a->second : "?") : "-";
        out.push_back(p);
    }
    SetupDiDestroyDeviceInfoList(h);
#endif
    return out;
}

}  // namespace afe
