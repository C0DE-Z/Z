#include "core/logging.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace AppLogging {

// GUI builds may need to reconnect redirected console streams.
void writeStderr(const char* data, size_t size) {
#ifdef _WIN32
    HANDLE handle = GetStdHandle(STD_ERROR_HANDLE);
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(handle, data, static_cast<DWORD>(size), &written, nullptr);
        return;
    }
#endif
    std::fwrite(data, 1, size, stderr);
    std::fflush(stderr);
}

} // namespace AppLogging
