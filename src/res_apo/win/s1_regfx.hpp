#pragma once
// Exact backup and restore of one registry key tree (an endpoint's FxProperties).
// The whole key is saved: every value with its type and bytes, every subkey, and each key's
// security descriptor (compared afterwards, never changed).

#include <windows.h>

#include <map>
#include <string>
#include <vector>

namespace res::s1 {

struct RegValue {
    std::wstring name;
    DWORD type = 0;
    std::vector<BYTE> data;
    bool operator==(const RegValue&) const = default;
};

struct RegKeyData {
    std::wstring sddl;            // owner, group and DACL
    std::vector<RegValue> values; // sorted by name
    bool operator==(const RegKeyData&) const = default;
};

struct RegTree {
    bool exists = false;
    std::map<std::wstring, RegKeyData> keys; // path relative to the root key; "" is the root key itself
    bool operator==(const RegTree&) const = default;
};

// Reads the tree under root\path. `error` is ERROR_SUCCESS when it was read completely
// (a missing key is a successful read with exists == false).
RegTree read_tree(HKEY root, const std::wstring& path, LONG& error);

// Makes root\path equal to `want`: only differences are written. Returns the first error.
LONG restore_tree(HKEY root, const std::wstring& path, const RegTree& want);

// Sets (or, with empty data and type REG_NONE, deletes) values in root\path, creating the key.
struct RegChange {
    std::wstring name;
    DWORD type = REG_NONE;
    std::vector<BYTE> data;
};
LONG apply_changes(HKEY root, const std::wstring& path, const std::vector<RegChange>& changes);

// Human-readable list of differences, empty when equal.
std::vector<std::wstring> diff_trees(const RegTree& before, const RegTree& after);

// Backup file. save_backup never replaces a file and leaves either a complete one or none;
// load_backup refuses a truncated or damaged file.
struct Backup {
    std::wstring selector; // the device name given on the command line
    std::wstring endpoint_id;
    std::wstring key_path;
    RegTree tree;
    bool operator==(const Backup&) const = default;
};
std::wstring backup_part(const std::wstring& file); // the name while it is being written
bool save_backup(const std::wstring& file, const Backup& b);
bool load_backup(const std::wstring& file, Backup& b);

std::vector<BYTE> sz_data(const std::wstring& s);
std::vector<BYTE> multi_sz_data(const std::vector<std::wstring>& list);

} // namespace res::s1
