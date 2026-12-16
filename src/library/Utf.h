#pragma once
// UTF-8 <-> wide string helpers for the library code. On Windows these use the Win32 conversion
// functions; elsewhere (only used by the portable unit test of LibraryDb) a minimal fallback.
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace library {

inline std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
#ifdef _WIN32
    const int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(size_t(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), out.data(), len, nullptr, nullptr);
    return out;
#else
    std::string out;
    for (wchar_t wc : wide) {
        unsigned long c = static_cast<unsigned long>(wc);
        if (c < 0x80) out += char(c);
        else if (c < 0x800) { out += char(0xC0 | (c >> 6)); out += char(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += char(0xE0 | (c >> 12)); out += char(0x80 | ((c >> 6) & 0x3F)); out += char(0x80 | (c & 0x3F)); }
        else { out += char(0xF0 | (c >> 18)); out += char(0x80 | ((c >> 12) & 0x3F)); out += char(0x80 | ((c >> 6) & 0x3F)); out += char(0x80 | (c & 0x3F)); }
    }
    return out;
#endif
}

inline std::wstring fromUtf8(const std::string& narrow) {
    if (narrow.empty()) return {};
#ifdef _WIN32
    const int len = MultiByteToWideChar(CP_UTF8, 0, narrow.data(), int(narrow.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(size_t(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, narrow.data(), int(narrow.size()), out.data(), len);
    return out;
#else
    std::wstring out;
    for (size_t i = 0; i < narrow.size();) {
        const unsigned char c = static_cast<unsigned char>(narrow[i]);
        unsigned long cp = c;
        int extra = 0;
        if (c >= 0xF0) { cp = c & 0x07; extra = 3; }
        else if (c >= 0xE0) { cp = c & 0x0F; extra = 2; }
        else if (c >= 0xC0) { cp = c & 0x1F; extra = 1; }
        ++i;
        while (extra-- > 0 && i < narrow.size()) cp = (cp << 6) | (static_cast<unsigned char>(narrow[i++]) & 0x3F);
        out += static_cast<wchar_t>(cp);
    }
    return out;
#endif
}

}  // namespace library
