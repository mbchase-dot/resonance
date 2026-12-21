// The folder run 3 runs from. It is used by an elevated program and C:\ lets every user create
// folders, so it is made with its permissions in one step and never taken over from anyone.

#include "s1_env.hpp"
#include "s1_run3.hpp"

namespace res::s1 {
namespace {

const wchar_t* const kFiles[] = {L"s1tool.exe", L"ResonanceS1Apo.dll", L"run-s1-user.cmd"};
const wchar_t kUserLogName[] = L"s1-user-log.txt";

bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

// Deletes our own files and the folder if it is empty then. Nothing else is ever deleted.
bool remove_folder(const std::wstring& folder, DWORD wait_ms) {
    const DWORD attributes = GetFileAttributesW(folder.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return true;
    if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) { // a link is removed without following it
        for (const ULONGLONG end = GetTickCount64() + wait_ms;; Sleep(250)) {
            bool gone = true;
            for (const wchar_t* name : {kFiles[0], kFiles[1], kFiles[2], kUserLogName}) {
                const std::wstring file = folder + L"\\" + name;
                gone = (DeleteFileW(file.c_str()) || !exists(file)) && gone;
            }
            if (gone || GetTickCount64() > end) break;
        }
    }
    return RemoveDirectoryW(folder.c_str()) != 0;
}

bool fill_folder(const std::wstring& folder) {
    if (!create_folder(folder, kWorkFolderAccess)) { // fails if it exists, so it is ours alone
        finding(Finding::refused, L"cannot create " + folder + L": Win32 error " + win32_text(GetLastError()));
        return false;
    }
    for (const wchar_t* name : kFiles)
        if (!CopyFileW((own_directory() + L"\\" + name).c_str(), (folder + L"\\" + name).c_str(), TRUE)) {
            finding(Finding::refused, L"cannot copy " + std::wstring(name) + L" to " + folder + L": Win32 error " + win32_text(GetLastError()));
            return false;
        }
    if (!create_file(folder + L"\\" + kUserLogName, kUserLogAccess)) {
        finding(Finding::refused, L"cannot create " + folder + L"\\" + kUserLogName + L": Win32 error " + win32_text(GetLastError()));
        return false;
    }
    return true;
}

} // namespace

int create_work_folder(const std::wstring& folder) {
    ToolLock lock;
    if (!guards(L"workdir") || !lock.take()) return kRefused;
    if (!remove_folder(folder, 2000)) {
        finding(Finding::refused, folder + L" exists already and cannot be replaced: Win32 error " + win32_text(GetLastError()) +
                                      L". Close an open run-s1-user.cmd window, delete the folder, start again.");
        return kRefused;
    }
    if (!fill_folder(folder)) {
        remove_folder(folder, 0);
        return kRefused;
    }
    say(L"work folder %ls: %ls", folder.c_str(), file_sddl(folder).c_str());
    say(L"  s1tool.exe: %ls", file_sddl(folder + L"\\s1tool.exe").c_str());
    say(L"  %ls: %ls", kUserLogName, file_sddl(folder + L"\\" + kUserLogName).c_str());
    return kDone;
}

int remove_work_folder(const std::wstring& folder) {
    ToolLock lock;
    if (!guards(L"workdir") || !lock.take()) return kRefused; // another run may still need it
    if (remove_folder(folder, 5000)) return kDone;
    say(L"%ls could not be deleted (is the run-s1-user.cmd window still open?). Delete it by hand.", folder.c_str());
    return kIncomplete;
}

} // namespace res::s1
