/* CI smoke test for the Windows-only plugin DLLs, run under wine by tools/ci_linux.sh.
 * usage: dll_smoke.exe <dll> <export>...
 * Loads the DLL (imports resolved, DllMain run), then checks that every named export exists.
 * Pass --version-proxy as the first export to also call the proxy's GetFileVersionInfoSizeW
 * on kernel32.dll, which only succeeds if version.dll forwards to the real system DLL.
 * Exit code 0 = pass. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef DWORD(WINAPI* PFN_GetFileVersionInfoSizeW)(LPCWSTR, LPDWORD);

int wmain(int argc, wchar_t** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: dll_smoke.exe <dll> <export>...\n"); return 2; }
    HMODULE m = LoadLibraryExW(argv[1], NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) { fprintf(stderr, "FAIL %ls: LoadLibrary error %lu\n", argv[1], GetLastError()); return 1; }
    int failed = 0;
    for (int i = 2; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--version-proxy")) {
            PFN_GetFileVersionInfoSizeW f = (PFN_GetFileVersionInfoSizeW)GetProcAddress(m, "GetFileVersionInfoSizeW");
            DWORD handle = 0, size = f ? f(L"kernel32.dll", &handle) : 0;
            if (!size) { fprintf(stderr, "FAIL %ls: forwarded GetFileVersionInfoSizeW returned 0\n", argv[1]); failed = 1; }
            continue;
        }
        char name[256];
        WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, name, sizeof name, NULL, NULL);
        if (!GetProcAddress(m, name)) { fprintf(stderr, "FAIL %ls: missing export %s\n", argv[1], name); failed = 1; }
    }
    if (!failed) printf("ok %ls (%d checks)\n", argv[1], argc - 2);
    return failed;
}
