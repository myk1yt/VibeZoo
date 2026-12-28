// Test helper: exits immediately after spawning a grandchild that inherits
// stdout and outlives it (simulates a git hook / daemon holding the pipe open).
// No window, no output of its own. The grandchild is cmd /c ping loopback.
#include <windows.h>

int wmain() {
    wchar_t cmd[] = L"C:\\Windows\\System32\\ping.exe -n 30 127.0.0.1";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    // bInheritHandles=TRUE so the grandchild keeps our stdout write end open.
    PROCESS_INFORMATION pi{};
    if (::CreateProcessW(nullptr, cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                         &si, &pi) != 0) {
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
    }
    return 0;
}
