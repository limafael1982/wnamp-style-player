#include "gdrive/BuiltinClient.h"

#include "gdrive_builtin_client.h"  // generated into the build folder by CMake

namespace gdrive {

std::wstring builtinClientId() { return WNAMP_GDRIVE_BUILTIN_CLIENT_ID; }
std::wstring builtinClientSecret() { return WNAMP_GDRIVE_BUILTIN_CLIENT_SECRET; }

}  // namespace gdrive
