// A folder link on Windows, which needs no privilege. Nothing but system headers, so that any test can have it.
#pragma once

#include <cstring>
#include <filesystem>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

namespace install_fixtures {

inline bool CreateJunction(const std::filesystem::path& link, const std::filesystem::path& target) {
    std::filesystem::create_directory(link);
    HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    struct {
        DWORD tag;
        WORD length, reserved, sub_offset, sub_length, print_offset, print_length;
        wchar_t text[2048];
    } data{};
    const std::wstring print = std::filesystem::absolute(target).make_preferred().wstring();
    const std::wstring sub = std::wstring(L"\\??\\") + print;
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    data.sub_length = WORD(sub.size() * 2);
    data.print_offset = WORD((sub.size() + 1) * 2);
    data.print_length = WORD(print.size() * 2);
    std::memcpy(data.text, sub.c_str(), (sub.size() + 1) * 2);
    std::memcpy(reinterpret_cast<char*>(data.text) + data.print_offset, print.c_str(), (print.size() + 1) * 2);
    data.length = WORD(8 + data.print_offset + data.print_length + 2);
    DWORD done = 0;
    const bool ok =
        DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, DWORD(8 + data.length), nullptr, 0, &done, nullptr);
    CloseHandle(handle);
    return ok;
}

}  // namespace install_fixtures
#endif
