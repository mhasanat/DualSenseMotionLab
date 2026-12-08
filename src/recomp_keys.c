#include "recomp_keys.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>

bool recomp_in_foreground(RecompKeys *keys)
{
    HWND window = GetForegroundWindow();
    DWORD pid = 0;
    if (window)
        GetWindowThreadProcessId(window, &pid);
    if (window == keys->foreground_window && pid == keys->foreground_process)
        return keys->foreground_is_game;

    keys->foreground_window = window;
    keys->foreground_process = pid;
    keys->foreground_is_game = false;
    HANDLE process = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
    if (process) {
        wchar_t path[4096];
        DWORD length = sizeof path / sizeof *path;
        if (QueryFullProcessImageNameW(process, 0, path, &length)) {
            const wchar_t *name = wcsrchr(path, L'\\');
            keys->foreground_is_game = name && _wcsicmp(name + 1, L"ringfit.exe") == 0;
        }
        CloseHandle(process);
    }
    return keys->foreground_is_game;
}

bool recomp_set_squat_key(RecompKeys *keys, bool down)
{
    if (down == keys->key_down)
        return true;
    if (down && (!recomp_in_foreground(keys) || (GetAsyncKeyState(VK_LCONTROL) & 0x8000)))
        return true;

    enum { LEFT_CTRL_SCANCODE = 0x1d };
    INPUT input = {
        .type = INPUT_KEYBOARD,
        .ki = {.wScan = LEFT_CTRL_SCANCODE, .dwFlags = KEYEVENTF_SCANCODE | (down ? 0 : KEYEVENTF_KEYUP)},
    };
    if (SendInput(1, &input, sizeof input) != 1)
        return false;
    keys->key_down = down;
    return true;
}
