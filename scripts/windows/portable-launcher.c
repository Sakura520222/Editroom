#include <windows.h>
#include <shellapi.h>
#include <wchar.h>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR args, int show)
{
    (void)instance;
    (void)previous;
    wchar_t root[32768], target[32768];
    DWORD length = GetModuleFileNameW(NULL, root, ARRAYSIZE(root));
    wchar_t *slash = length && length < ARRAYSIZE(root) ? wcsrchr(root, L'\\') : NULL;
    if (slash) {
        *slash = L'\0';
        if (swprintf(target, ARRAYSIZE(target), L"%ls\\bin\\editroom_qt.exe", root) > 0 &&
            (INT_PTR)ShellExecuteW(NULL, NULL, target, args, root, show ? show : SW_SHOWNORMAL) > 32)
            return 0;
    }
    MessageBoxW(NULL, L"Could not open Editroom. Extract the entire portable ZIP and keep its folders together.",
                L"Editroom", MB_ICONERROR | MB_OK);
    return 1;
}
