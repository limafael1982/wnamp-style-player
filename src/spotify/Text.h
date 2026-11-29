#pragma once
// UTF-8 / UTF-16 conversion and percent-encoding helpers shared by the Spotify code.
#include <windows.h>

#include <string>

namespace spotify {

inline std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), out.data(), len, nullptr, nullptr);
    return out;
}

inline std::wstring fromUtf8(const std::string& narrow) {
    if (narrow.empty()) return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, narrow.data(), int(narrow.size()), nullptr, 0);
    std::wstring out(size_t(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, narrow.data(), int(narrow.size()), out.data(), len);
    return out;
}

// RFC 3986 percent-encoding of everything except the unreserved characters.
inline std::string urlEncode(const std::string& text) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char ch : text) {
        const bool unreserved = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                                ch == '-' || ch == '_' || ch == '.' || ch == '~';
        if (unreserved) {
            out += char(ch);
        } else {
            out += '%';
            out += hex[ch >> 4];
            out += hex[ch & 15];
        }
    }
    return out;
}

}  // namespace spotify
