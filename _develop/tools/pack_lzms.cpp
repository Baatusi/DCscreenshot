#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <compressapi.h>
#include <cstdio>
#include <vector>

// Tiny native build-time helper: compresses DCscreenshot.exe with Windows built-in LZMS (cabinet.dll)
// so DCscreenshotSetup.exe embeds a compact payload with zero third-party tools.
int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        fwprintf(stderr, L"Usage: pack_lzms <input> <output>\n");
        return 1;
    }

    HANDLE hIn = CreateFileW(argv[1], GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hIn == INVALID_HANDLE_VALUE) {
        fwprintf(stderr, L"Failed to open input: %ls\n", argv[1]);
        return 1;
    }

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(hIn, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(hIn);
        fwprintf(stderr, L"Invalid input file size.\n");
        return 1;
    }

    std::vector<BYTE> src(static_cast<size_t>(sz.QuadPart));
    DWORD readBytes = 0;
    if (!ReadFile(hIn, src.data(), static_cast<DWORD>(src.size()), &readBytes, nullptr) || readBytes != src.size()) {
        CloseHandle(hIn);
        fwprintf(stderr, L"Failed to read input.\n");
        return 1;
    }
    CloseHandle(hIn);

    COMPRESSOR_HANDLE hComp = nullptr;
    if (!CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &hComp)) {
        fwprintf(stderr, L"CreateCompressor(LZMS) failed: %lu\n", GetLastError());
        return 1;
    }

    SIZE_T dstBufSize = 0;
    Compress(hComp, src.data(), src.size(), nullptr, 0, &dstBufSize);
    if (dstBufSize == 0) {
        CloseCompressor(hComp);
        fwprintf(stderr, L"Compress size query failed.\n");
        return 1;
    }

    std::vector<BYTE> dst(dstBufSize);
    SIZE_T compSize = 0;
    if (!Compress(hComp, src.data(), src.size(), dst.data(), dst.size(), &compSize)) {
        DWORD err = GetLastError();
        CloseCompressor(hComp);
        fwprintf(stderr, L"Compress failed: %lu\n", err);
        return 1;
    }
    CloseCompressor(hComp);

    HANDLE hOut = CreateFileW(argv[2], GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) {
        fwprintf(stderr, L"Failed to create output: %ls\n", argv[2]);
        return 1;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(hOut, dst.data(), static_cast<DWORD>(compSize), &written, nullptr);
    CloseHandle(hOut);
    if (!ok || written != static_cast<DWORD>(compSize)) {
        fwprintf(stderr, L"Failed to write compressed payload.\n");
        return 1;
    }

    wprintf(L"LZMS packed %zu -> %zu bytes (%.1f%%)\n",
            src.size(), compSize, (100.0 * static_cast<double>(compSize)) / static_cast<double>(src.size()));
    return 0;
}
