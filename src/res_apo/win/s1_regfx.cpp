#include "s1_regfx.hpp"

#include <sddl.h>

#include <algorithm>
#include <cwchar>
#include <sstream>

namespace res::s1 {
namespace {

bool enable_privilege(const wchar_t* name) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return false;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    const bool ok = LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid) &&
                    AdjustTokenPrivileges(tok, FALSE, &tp, sizeof tp, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(tok);
    return ok;
}

// Opens a key for changes. Administrators may set values under MMDevices but not create or
// delete keys, so on "access denied" this uses the documented backup/restore route
// (REG_OPTION_BACKUP_RESTORE with SeBackupPrivilege and SeRestorePrivilege). That leaves the
// key's owner and permissions alone: there is nothing to put back afterwards.
enum class Need { set_values, create, remove };
LONG open_for_change(HKEY root, const std::wstring& path, Need need, HKEY& out) {
    out = nullptr;
    const REGSAM access = KEY_READ | KEY_SET_VALUE | (need == Need::remove ? DELETE : 0u);
    const LONG r = RegOpenKeyExW(root, path.c_str(), 0, access, &out);
    if (r == ERROR_SUCCESS) return r;
    if (r == ERROR_FILE_NOT_FOUND && need != Need::create) return r;
    if (r != ERROR_FILE_NOT_FOUND && r != ERROR_ACCESS_DENIED) return r;
    const bool backup = enable_privilege(L"SeBackupPrivilege");
    const bool restore = enable_privilege(L"SeRestorePrivilege");
    const DWORD options = backup && restore ? REG_OPTION_BACKUP_RESTORE : REG_OPTION_NON_VOLATILE;
    return RegCreateKeyExW(root, path.c_str(), 0, nullptr, options, access, nullptr, &out, nullptr);
}

// Deletes a key with everything in it. Works on the opened handle (NtDeleteKey): deleting by
// name would run a second access check that ignores the backup/restore route.
LONG delete_tree(HKEY root, const std::wstring& path) {
    HKEY k = nullptr;
    LONG r = open_for_change(root, path, Need::remove, k);
    if (r == ERROR_FILE_NOT_FOUND) return ERROR_SUCCESS;
    if (r != ERROR_SUCCESS) return r;
    wchar_t name[256];
    for (DWORD len = 256; (r = RegEnumKeyExW(k, 0, name, &len, nullptr, nullptr, nullptr, nullptr)) == ERROR_SUCCESS; len = 256) {
        r = delete_tree(root, path + L"\\" + name);
        if (r != ERROR_SUCCESS) break;
    }
    if (r == ERROR_NO_MORE_ITEMS) {
        using DeleteKey = LONG(NTAPI*)(HANDLE);
        using ToWin32 = ULONG(NTAPI*)(LONG);
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto remove = reinterpret_cast<DeleteKey>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtDeleteKey")));
        const auto to_win32 = reinterpret_cast<ToWin32>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlNtStatusToDosError")));
        const LONG status = remove && to_win32 ? remove(k) : -1;
        r = status >= 0 ? ERROR_SUCCESS : to_win32 ? static_cast<LONG>(to_win32(status)) : ERROR_PROC_NOT_FOUND;
    }
    RegCloseKey(k);
    return r;
}

std::wstring key_sddl(HKEY k) {
    constexpr SECURITY_INFORMATION kWhat = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    DWORD size = 0;
    RegGetKeySecurity(k, kWhat, nullptr, &size);
    std::vector<BYTE> sd(size);
    if (size == 0 || RegGetKeySecurity(k, kWhat, sd.data(), &size) != ERROR_SUCCESS) return L"?";
    LPWSTR s = nullptr;
    if (!ConvertSecurityDescriptorToStringSecurityDescriptorW(sd.data(), SDDL_REVISION_1, kWhat, &s, nullptr)) return L"?";
    std::wstring out = s;
    LocalFree(s);
    return out;
}

LONG read_key(HKEY root, const std::wstring& path, const std::wstring& relative, RegTree& tree) {
    HKEY k = nullptr;
    LONG r = RegOpenKeyExW(root, path.c_str(), 0, KEY_READ, &k);
    if (r != ERROR_SUCCESS) return r;
    RegKeyData data;
    data.sddl = key_sddl(k);
    DWORD subkeys = 0, max_sub = 0, values = 0, max_name = 0, max_data = 0;
    r = RegQueryInfoKeyW(k, nullptr, nullptr, nullptr, &subkeys, &max_sub, nullptr, &values, &max_name, &max_data, nullptr, nullptr);
    for (DWORD i = 0; r == ERROR_SUCCESS && i < values; ++i) {
        std::vector<wchar_t> name(max_name + 1u);
        RegValue v;
        v.data.resize(max_data + 2u);
        DWORD name_len = static_cast<DWORD>(name.size()), size = static_cast<DWORD>(v.data.size());
        r = RegEnumValueW(k, i, name.data(), &name_len, nullptr, &v.type, v.data.data(), &size);
        if (r != ERROR_SUCCESS) break;
        v.name.assign(name.data(), name_len);
        v.data.resize(size);
        data.values.push_back(std::move(v));
    }
    std::vector<std::wstring> children;
    for (DWORD i = 0; r == ERROR_SUCCESS && i < subkeys; ++i) {
        std::vector<wchar_t> name(max_sub + 1u);
        DWORD len = static_cast<DWORD>(name.size());
        r = RegEnumKeyExW(k, i, name.data(), &len, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_SUCCESS) children.emplace_back(name.data(), len);
    }
    RegCloseKey(k);
    if (r != ERROR_SUCCESS) return r;
    std::sort(data.values.begin(), data.values.end(), [](const RegValue& a, const RegValue& b) { return a.name < b.name; });
    tree.keys[relative] = std::move(data);
    for (const auto& c : children) {
        r = read_key(root, path + L"\\" + c, relative.empty() ? c : relative + L"\\" + c, tree);
        if (r != ERROR_SUCCESS) return r;
    }
    return ERROR_SUCCESS;
}

const RegValue* find_value(const RegKeyData& k, const std::wstring& name) {
    for (const auto& v : k.values)
        if (_wcsicmp(v.name.c_str(), name.c_str()) == 0) return &v;
    return nullptr;
}

std::string hex(const BYTE* p, size_t n) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    return s.empty() ? "-" : s;
}

int nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool unhex(const std::string& s, std::vector<BYTE>& out) {
    out.clear();
    if (s == "-") return true;
    if (s.empty() || s.size() % 2 != 0) return false;
    for (size_t i = 0; i < s.size(); i += 2) {
        const int hi = nibble(s[i]), lo = nibble(s[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<BYTE>(hi * 16 + lo));
    }
    return true;
}

std::string hex(const std::wstring& w) { return hex(reinterpret_cast<const BYTE*>(w.data()), w.size() * sizeof(wchar_t)); }

bool unhex(const std::string& s, std::wstring& out) {
    std::vector<BYTE> b;
    if (!unhex(s, b) || b.size() % sizeof(wchar_t) != 0) return false;
    out.assign(b.size() / sizeof(wchar_t), L'\0');
    if (!b.empty()) std::copy(b.begin(), b.end(), reinterpret_cast<BYTE*>(out.data()));
    return true;
}

} // namespace

RegTree read_tree(HKEY root, const std::wstring& path, LONG& error) {
    RegTree t;
    error = read_key(root, path, L"", t);
    if (error == ERROR_FILE_NOT_FOUND && t.keys.empty()) {
        error = ERROR_SUCCESS;
        return t;
    }
    t.exists = error == ERROR_SUCCESS;
    return t;
}

LONG restore_tree(HKEY root, const std::wstring& path, const RegTree& want) {
    if (!want.exists) return delete_tree(root, path);
    LONG error = ERROR_SUCCESS;
    const RegTree now = read_tree(root, path, error);
    if (error != ERROR_SUCCESS) return error;
    LONG first = ERROR_SUCCESS;
    auto note = [&](LONG r) {
        if (r != ERROR_SUCCESS && first == ERROR_SUCCESS) first = r;
    };
    // Keys that were not there before. Children sort after their parent, so go backwards.
    for (auto it = now.keys.rbegin(); it != now.keys.rend(); ++it)
        if (!it->first.empty() && !want.keys.contains(it->first)) note(delete_tree(root, path + L"\\" + it->first));
    for (const auto& [relative, data] : want.keys) {
        const auto have = now.keys.find(relative);
        if (have != now.keys.end() && have->second.values == data.values) continue;
        HKEY k = nullptr;
        const LONG r = open_for_change(root, relative.empty() ? path : path + L"\\" + relative, Need::create, k);
        note(r);
        if (r != ERROR_SUCCESS) continue;
        if (have != now.keys.end())
            for (const auto& v : have->second.values)
                if (!find_value(data, v.name)) note(RegDeleteValueW(k, v.name.c_str()));
        for (const auto& v : data.values) {
            const RegValue* old = have != now.keys.end() ? find_value(have->second, v.name) : nullptr;
            if (old && *old == v) continue;
            note(RegSetValueExW(k, v.name.c_str(), 0, v.type, v.data.data(), static_cast<DWORD>(v.data.size())));
        }
        RegCloseKey(k);
    }
    return first;
}

LONG apply_changes(HKEY root, const std::wstring& path, const std::vector<RegChange>& changes) {
    HKEY k = nullptr;
    LONG r = open_for_change(root, path, Need::create, k);
    if (r != ERROR_SUCCESS) return r;
    for (const auto& c : changes) {
        if (c.type == REG_NONE && c.data.empty()) {
            r = RegDeleteValueW(k, c.name.c_str());
            if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
        } else {
            r = RegSetValueExW(k, c.name.c_str(), 0, c.type, c.data.data(), static_cast<DWORD>(c.data.size()));
        }
        if (r != ERROR_SUCCESS) break;
    }
    RegCloseKey(k);
    return r;
}

std::vector<std::wstring> diff_trees(const RegTree& before, const RegTree& after) {
    std::vector<std::wstring> out;
    if (before.exists != after.exists) {
        out.push_back(before.exists ? L"the key is gone" : L"the key exists now but did not before");
        return out;
    }
    for (const auto& [path, data] : before.keys) {
        const auto it = after.keys.find(path);
        const std::wstring where = path.empty() ? L"" : path + L" ";
        if (it == after.keys.end()) {
            out.push_back(L"subkey missing: " + path);
            continue;
        }
        for (const auto& v : data.values) {
            const RegValue* now = find_value(it->second, v.name);
            if (!now) out.push_back(where + L"value missing: " + v.name);
            else if (!(*now == v)) out.push_back(where + L"value differs: " + v.name);
        }
        for (const auto& v : it->second.values)
            if (!find_value(data, v.name)) out.push_back(where + L"extra value: " + v.name);
        if (it->second.sddl != data.sddl) out.push_back(where + L"permissions differ: " + data.sddl + L" -> " + it->second.sddl);
    }
    for (const auto& entry : after.keys)
        if (!before.keys.contains(entry.first)) out.push_back(L"extra subkey: " + entry.first);
    return out;
}

std::wstring backup_part(const std::wstring& file) { return file + L".part"; }

bool save_backup(const std::wstring& file, const Backup& b) {
    std::ostringstream os;
    os << "resonance-s1-backup 2\n"
       << "selector " << hex(b.selector) << "\n"
       << "endpoint " << hex(b.endpoint_id) << "\n"
       << "path " << hex(b.key_path) << "\n"
       << "exists " << (b.tree.exists ? 1 : 0) << "\n";
    for (const auto& [path, data] : b.tree.keys) {
        os << "key " << hex(path) << " " << hex(data.sddl) << "\n";
        for (const auto& v : data.values) os << "value " << hex(v.name) << " " << v.type << " " << hex(v.data.data(), v.data.size()) << "\n";
    }
    os << "end\n";
    const std::string text = os.str();
    // Written under another name first: a file called `file` is always a complete one, also
    // after a crash or a full disk.
    const std::wstring part = backup_part(file);
    HANDLE f = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size() && FlushFileBuffers(f);
    CloseHandle(f);
    // Fails if `file` exists: never overwrite an earlier backup, it may hold the only true original.
    ok = ok && MoveFileExW(part.c_str(), file.c_str(), MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(part.c_str());
    return ok;
}

bool load_backup(const std::wstring& file, Backup& b) {
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::string text;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof buf, &got, nullptr) && got) text.append(buf, got);
    CloseHandle(f);
    b = {};
    std::istringstream is(text);
    std::string line;
    if (!std::getline(is, line) || line != "resonance-s1-backup 2") return false;
    RegKeyData* key = nullptr;
    bool ended = false;
    while (std::getline(is, line)) {
        std::istringstream ls(line);
        std::string tag, a, c;
        ls >> tag;
        if (tag == "end") {
            ended = true;
            break;
        }
        if (tag == "selector") {
            if (!(ls >> a) || !unhex(a, b.selector)) return false;
        } else if (tag == "endpoint") {
            if (!(ls >> a) || !unhex(a, b.endpoint_id)) return false;
        } else if (tag == "path") {
            if (!(ls >> a) || !unhex(a, b.key_path)) return false;
        } else if (tag == "exists") {
            int e = 0;
            if (!(ls >> e)) return false;
            b.tree.exists = e != 0;
        } else if (tag == "key") {
            std::wstring path, sddl;
            if (!(ls >> a >> c) || !unhex(a, path) || !unhex(c, sddl)) return false;
            key = &b.tree.keys[path];
            key->sddl = sddl;
        } else if (tag == "value") {
            RegValue v;
            if (!key || !(ls >> a >> v.type >> c) || !unhex(a, v.name) || !unhex(c, v.data)) return false;
            key->values.push_back(std::move(v));
        } else {
            return false;
        }
    }
    return ended && !b.endpoint_id.empty() && !b.key_path.empty();
}

std::vector<BYTE> sz_data(const std::wstring& s) {
    const auto* p = reinterpret_cast<const BYTE*>(s.c_str());
    return {p, p + (s.size() + 1) * sizeof(wchar_t)};
}

std::vector<BYTE> multi_sz_data(const std::vector<std::wstring>& list) {
    std::vector<BYTE> out;
    for (const auto& s : list) {
        const auto one = sz_data(s);
        out.insert(out.end(), one.begin(), one.end());
    }
    out.insert(out.end(), sizeof(wchar_t), BYTE{0});
    return out;
}

} // namespace res::s1
