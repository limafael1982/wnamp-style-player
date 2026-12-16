#pragma once
#include <string>

// The Google OAuth client (type "Desktop app") built into this copy of Wnamp, so users only click
// "Connect" and sign in with their Google account. It is set at build time (see local.config.ps1 and
// build.ps1) and never committed. Google does not treat a desktop client's secret as confidential:
// shipping it inside the app is the intended use.
namespace gdrive {

std::wstring builtinClientId();      // empty if this build has none
std::wstring builtinClientSecret();
inline bool hasBuiltinClient() { return !builtinClientId().empty() && !builtinClientSecret().empty(); }

}  // namespace gdrive
