#include "core/logging.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace AppLogging {

// A windowed (GUI-subsystem) build has no console, and the C runtime does not
// always attach stderr to an inherited pipe. Write to the inherited handle
// directly so smoke tests and terminals that redirect output still get logs.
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
