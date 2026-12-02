#pragma once
// A top-down 24-bit RGB buffer as an uncompressed BMP.
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

inline bool WriteBmp24(const std::wstring& path, int W, int H, const std::vector<BYTE>& rgb) {
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(BITMAPINFOHEADER);
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof(ih);
    ih.biWidth = W;
    ih.biHeight = H;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    ih.biCompression = BI_RGB;
    int stride = (W * 3 + 3) & ~3;  // rows are padded to 4 bytes
    std::vector<BYTE> rows((size_t)stride * H);
    for (int y = 0; y < H; y++) memcpy(rows.data() + (size_t)y * stride, rgb.data() + (size_t)y * W * 3, (size_t)W * 3);
    fh.bfSize = fh.bfOffBits + (DWORD)rows.size();
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    bool ok = fwrite(&fh, sizeof(fh), 1, f) == 1 && fwrite(&ih, sizeof(ih), 1, f) == 1 &&
              fwrite(rows.data(), 1, rows.size(), f) == rows.size();
    fclose(f);
    return ok;
}
