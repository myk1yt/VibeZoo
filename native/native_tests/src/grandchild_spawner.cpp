// Test helper: exits immediately after spawning a grandchild that inherits
// stdout and outlives it (simulates a git hook / daemon holding the pipe open).
// No window, no output of its own. Windows: grandchild is cmd /c ping loopback.
// POSIX: grandchild is `sleep 30` inheriting the same stdout descriptor.
#ifdef _WIN32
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
#else
#include <unistd.h>

int main() {
    const pid_t pid = ::fork();
    if (pid == 0) {
        // Grandchild inherits our stdout; the parent harness's process-group
        // kill reaps it together with us when the run finishes.
        ::execl("/bin/sleep", "sleep", "30", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    return 0;
}
#endif
