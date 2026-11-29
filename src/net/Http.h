#pragma once
#include <string>

namespace net {
// Blocking HTTPS/HTTP GET through WinHTTP (call from a worker thread). Returns false on failure.
// Appends one line to wnamp_net.log next to the exe (diagnostics for network features).
void logNet(const std::wstring& line);
bool httpGet(const std::wstring& url, std::string& body);

struct HttpResponse {
    int status = 0;    // HTTP status code; 0 when no response was received
    std::string body;  // capped at 8 MiB
};
// General blocking request (call from a worker thread). `extraHeaders` is "Name: value\r\n..." text.
// Returns true when ANY HTTP response arrived (check response.status); false on a transport failure.
// Never logs headers, bodies or query strings, so tokens/codes passed through here stay out of the log.
bool httpRequest(const std::wstring& method, const std::wstring& url, const std::wstring& extraHeaders,
                 const std::string& requestBody, HttpResponse& response);
}
