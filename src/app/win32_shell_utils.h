#pragma once

#include <windows.h>

#include <cstddef>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

namespace spatial::shell_utils {

struct FileFilter {
    const wchar_t* label = nullptr;
    const wchar_t* pattern = nullptr;
};

enum class TextReadStatus {
    Ok,
    OpenFailed,
    Empty,
    TooLarge
};

struct OpenFileOptions {
    HWND owner = nullptr;
    const wchar_t* title = nullptr;
    std::initializer_list<FileFilter> filters;
};

struct SaveFileOptions {
    HWND owner = nullptr;
    const wchar_t* title = nullptr;
    const wchar_t* defExt = nullptr;
    std::wstring initialFileName;
    std::initializer_list<FileFilter> filters;
};

// Bounded UTF-8 Win32 clipboard reader: uses wcsnlen/strnlen, avoids off-by-NUL false rejections,
// and converts CF_TEXT via CP_ACP -> UTF-16 -> CP_UTF8 cleanly.
TextReadStatus readClipboardUtf8(HWND owner, size_t maxUtf8Bytes, std::string& out);

// Win32 UTF-8 clipboard writer with full GlobalFree cleanup on every failure path.
bool writeClipboardUtf8(HWND owner, std::string_view utf8);

// Path-only Win32 Open/Save dialogs (4096-char Unicode buffer + OFN_NOCHANGEDIR + safe double-NUL filter builder).
std::optional<std::wstring> showOpenFileDialog(const OpenFileOptions& opts);
std::optional<std::wstring> showSaveFileDialog(const SaveFileOptions& opts);

// Bounded UTF-8 text file reader (checks regular_file & file_size <= maxBytes before allocating!).
TextReadStatus readTextFileBounded(const std::filesystem::path& path, size_t maxBytes, std::string& out);

}  // namespace spatial::shell_utils
