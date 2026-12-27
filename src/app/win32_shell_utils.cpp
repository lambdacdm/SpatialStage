#include "app/win32_shell_utils.h"

#include <commdlg.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <vector>

namespace spatial::shell_utils {

namespace {

std::vector<wchar_t> buildDoubleNullFilter(std::initializer_list<FileFilter> filters) {
    std::vector<wchar_t> buf;
    for (const auto& f : filters) {
        if (!f.label || !*f.label || !f.pattern || !*f.pattern) continue;
        buf.insert(buf.end(), f.label, f.label + std::wcslen(f.label));
        buf.push_back(L'\0');
        buf.insert(buf.end(), f.pattern, f.pattern + std::wcslen(f.pattern));
        buf.push_back(L'\0');
    }
    if (buf.empty()) {
        static constexpr wchar_t kDefault[] = L"All Files (*.*)\0*.*\0";
        buf.assign(kDefault, kDefault + (sizeof(kDefault) / sizeof(wchar_t)) - 1);
    }
    buf.push_back(L'\0');
    return buf;
}

}  // namespace

TextReadStatus readClipboardUtf8(HWND owner, size_t maxUtf8Bytes, std::string& out) {
    out.clear();
    if (!OpenClipboard(owner)) return TextReadStatus::OpenFailed;

    TextReadStatus status = TextReadStatus::Empty;
    if (HANDLE hUni = GetClipboardData(CF_UNICODETEXT)) {
        const SIZE_T bytes = GlobalSize(hUni);
        if (bytes > 0) {
            if (const wchar_t* ws = static_cast<const wchar_t*>(GlobalLock(hUni))) {
                const size_t maxChars = bytes / sizeof(wchar_t);
                const size_t len = wcsnlen(ws, maxChars);
                if (len == 0) {
                    status = TextReadStatus::Empty;
                } else if (len > maxUtf8Bytes) {
                    // Every UTF-16 code unit encodes to >= 1 UTF-8 byte -> guaranteed overflow!
                    status = TextReadStatus::TooLarge;
                } else {
                    const int need = WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len),
                                                         nullptr, 0, nullptr, nullptr);
                    if (need <= 0) {
                        status = TextReadStatus::Empty;
                    } else if (static_cast<size_t>(need) > maxUtf8Bytes) {
                        status = TextReadStatus::TooLarge;
                    } else {
                        out.resize(static_cast<size_t>(need));
                        WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len),
                                            out.data(), need, nullptr, nullptr);
                        status = TextReadStatus::Ok;
                    }
                }
                GlobalUnlock(hUni);
            }
        }
    } else if (HANDLE hAnsi = GetClipboardData(CF_TEXT)) {
        const SIZE_T bytes = GlobalSize(hAnsi);
        if (bytes > 0) {
            if (const char* s = static_cast<const char*>(GlobalLock(hAnsi))) {
                const size_t len = strnlen(s, bytes);
                if (len == 0) {
                    status = TextReadStatus::Empty;
                } else if (len > maxUtf8Bytes * 2u) {
                    status = TextReadStatus::TooLarge;
                } else {
                    const int wNeed = MultiByteToWideChar(CP_ACP, 0, s, static_cast<int>(len), nullptr, 0);
                    if (wNeed > 0) {
                        std::wstring tmpW(static_cast<size_t>(wNeed), L'\0');
                        MultiByteToWideChar(CP_ACP, 0, s, static_cast<int>(len), tmpW.data(), wNeed);
                        const int uNeed = WideCharToMultiByte(CP_UTF8, 0, tmpW.data(), wNeed,
                                                              nullptr, 0, nullptr, nullptr);
                        if (uNeed <= 0) {
                            status = TextReadStatus::Empty;
                        } else if (static_cast<size_t>(uNeed) > maxUtf8Bytes) {
                            status = TextReadStatus::TooLarge;
                        } else {
                            out.resize(static_cast<size_t>(uNeed));
                            WideCharToMultiByte(CP_UTF8, 0, tmpW.data(), wNeed,
                                                out.data(), uNeed, nullptr, nullptr);
                            status = TextReadStatus::Ok;
                        }
                    }
                }
                GlobalUnlock(hAnsi);
            }
        }
    }
    CloseClipboard();
    return status;
}

bool writeClipboardUtf8(HWND owner, std::string_view utf8) {
    const int wLen = utf8.empty()
        ? 0
        : MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (!utf8.empty() && wLen <= 0) return false;

    if (!OpenClipboard(owner)) return false;
    if (!EmptyClipboard()) {
        CloseClipboard();
        return false;
    }

    const size_t allocBytes = (static_cast<size_t>(wLen) + 1u) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, allocBytes);
    if (!hMem) {
        CloseClipboard();
        return false;
    }
    wchar_t* dst = static_cast<wchar_t*>(GlobalLock(hMem));
    if (!dst) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    if (wLen > 0) {
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), dst, wLen);
    }
    dst[wLen] = L'\0';
    GlobalUnlock(hMem);

    if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

std::optional<std::wstring> showOpenFileDialog(const OpenFileOptions& opts) {
    std::vector<wchar_t> filterBuf = buildDoubleNullFilter(opts.filters);
    std::wstring fileBuf(4096, L'\0');

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = opts.owner;
    ofn.lpstrFilter = filterBuf.data();
    ofn.lpstrFile = fileBuf.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
    ofn.lpstrTitle = opts.title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return std::nullopt;
    return std::wstring(fileBuf.c_str());
}

std::optional<std::wstring> showSaveFileDialog(const SaveFileOptions& opts) {
    std::vector<wchar_t> filterBuf = buildDoubleNullFilter(opts.filters);
    std::wstring fileBuf(4096, L'\0');
    if (!opts.initialFileName.empty()) {
        const size_t copyLen = std::min<size_t>(opts.initialFileName.size(), fileBuf.size() - 1u);
        std::wmemcpy(fileBuf.data(), opts.initialFileName.data(), copyLen);
        fileBuf[copyLen] = L'\0';
    }

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = opts.owner;
    ofn.lpstrFilter = filterBuf.data();
    ofn.lpstrFile = fileBuf.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
    ofn.lpstrTitle = opts.title;
    ofn.lpstrDefExt = opts.defExt;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) return std::nullopt;
    return std::wstring(fileBuf.c_str());
}

TextReadStatus readTextFileBounded(const std::filesystem::path& path, size_t maxBytes, std::string& out) {
    out.clear();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return TextReadStatus::OpenFailed;
    }
    const auto fsize = std::filesystem::file_size(path, ec);
    if (ec) return TextReadStatus::OpenFailed;
    if (fsize == 0) return TextReadStatus::Empty;
    if (fsize > maxBytes) return TextReadStatus::TooLarge;

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return TextReadStatus::OpenFailed;
    out.resize(static_cast<size_t>(fsize));
    ifs.read(out.data(), static_cast<std::streamsize>(fsize));
    const auto got = ifs.gcount();
    if (got <= 0) {
        out.clear();
        return TextReadStatus::Empty;
    }
    out.resize(static_cast<size_t>(got));
    return TextReadStatus::Ok;
}

}  // namespace spatial::shell_utils
