// Two registry functions newer than Windows XP, for the libraries that import
// them: SDL's notifications (SDL_windowsnotification.c, from SDL 3.5) do. XP
// refuses to start a program that imports a function it does not have, whether
// it is ever called or not (cmake/CheckXPImports.cmake).
//
// Linked into the program itself, these are found before advapi32's import
// library, both by their names and by the pointers a dllimport call goes
// through.

#include <windows.h>

// The headers declare neither for XP.
LSTATUS WINAPI RegSetKeyValueW(HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD type,
    LPCVOID data, DWORD size);
LSTATUS WINAPI RegDeleteKeyValueW(HKEY key, LPCWSTR subkey, LPCWSTR name);

LSTATUS WINAPI RegSetKeyValueW(HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD type,
    LPCVOID data, DWORD size)
{
    HKEY opened = key;
    LSTATUS status = ERROR_SUCCESS;

    if (subkey && *subkey)
        status = RegCreateKeyExW(key, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &opened, NULL);
    if (status != ERROR_SUCCESS)
        return status;
    status = RegSetValueExW(opened, name, 0, type, (const BYTE*)data, size);
    if (opened != key)
        RegCloseKey(opened);
    return status;
}

LSTATUS WINAPI RegDeleteKeyValueW(HKEY key, LPCWSTR subkey, LPCWSTR name)
{
    HKEY opened = key;
    LSTATUS status = ERROR_SUCCESS;

    if (subkey && *subkey)
        status = RegOpenKeyExW(key, subkey, 0, KEY_SET_VALUE, &opened);
    if (status != ERROR_SUCCESS)
        return status;
    status = RegDeleteValueW(opened, name);
    if (opened != key)
        RegCloseKey(opened);
    return status;
}

// What a dllimport call of each goes through.
__attribute__((used)) void* const vbam_imp_RegSetKeyValueW __asm__("__imp__RegSetKeyValueW@24")
    = (void*)RegSetKeyValueW;
__attribute__((used)) void* const vbam_imp_RegDeleteKeyValueW __asm__("__imp__RegDeleteKeyValueW@12")
    = (void*)RegDeleteKeyValueW;
