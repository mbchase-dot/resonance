#pragma once
// Describes access tokens and object security in plain text. Used by the S1 test APO (inside
// audiodg.exe) and by s1tool, so both sides of the shared-memory test report the same facts.
// Not for the real-time thread: everything here allocates.

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

namespace res::s1 {

struct TokenFacts {
    std::wstring user_sid;
    DWORD integrity_rid = 0;
    bool elevated = false;
    bool admins_enabled = false; // BUILTIN\Administrators present and not deny-only
    bool interactive = false;    // has the INTERACTIVE SID (S-1-5-4) the section's DACL grants
    bool restricted = false;     // has restricting SIDs: access checks run twice
    bool app_container = false;
};

inline std::wstring sid_text(PSID sid) {
    LPWSTR s = nullptr;
    if (!sid || !ConvertSidToStringSidW(sid, &s)) return L"?";
    std::wstring out = s;
    LocalFree(s);
    return out;
}

// Raw GetTokenInformation. Takes the class as an int because older SDK headers lack some of
// the newer names.
inline std::vector<BYTE> token_info(HANDLE token, int info_class) {
    const auto cls = static_cast<TOKEN_INFORMATION_CLASS>(info_class);
    DWORD size = 0;
    GetTokenInformation(token, cls, nullptr, 0, &size);
    std::vector<BYTE> buf(size ? size : sizeof(DWORD));
    if (!GetTokenInformation(token, cls, buf.data(), static_cast<DWORD>(buf.size()), &size)) buf.clear();
    return buf;
}

inline bool token_flag(HANDLE token, int info_class, bool& known) {
    DWORD v = 0, size = 0;
    known = GetTokenInformation(token, static_cast<TOKEN_INFORMATION_CLASS>(info_class), &v, sizeof v, &size) != 0;
    return known && v != 0;
}

inline const wchar_t* integrity_name(DWORD rid) {
    if (rid < 0x1000) return L"Untrusted";
    if (rid < 0x2000) return L"Low";
    if (rid < 0x3000) return L"Medium";
    if (rid < 0x4000) return L"High";
    return L"System";
}

inline TokenFacts token_facts(HANDLE token) {
    TokenFacts f;
    if (const auto u = token_info(token, TokenUser); !u.empty())
        f.user_sid = sid_text(reinterpret_cast<const TOKEN_USER*>(u.data())->User.Sid);
    if (const auto l = token_info(token, TokenIntegrityLevel); !l.empty()) {
        PSID sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(l.data())->Label.Sid;
        f.integrity_rid = *GetSidSubAuthority(sid, static_cast<DWORD>(*GetSidSubAuthorityCount(sid) - 1));
    }
    bool known = false;
    f.elevated = token_flag(token, TokenElevation, known);
    f.app_container = token_flag(token, 29 /* TokenIsAppContainer */, known);
    if (const auto g = token_info(token, TokenGroups); !g.empty()) {
        const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(g.data());
        for (DWORD i = 0; i < groups->GroupCount; ++i) {
            const bool on = (groups->Groups[i].Attributes & SE_GROUP_ENABLED) != 0 &&
                            (groups->Groups[i].Attributes & SE_GROUP_USE_FOR_DENY_ONLY) == 0;
            const std::wstring sid = sid_text(groups->Groups[i].Sid);
            if (on && sid == L"S-1-5-32-544") f.admins_enabled = true;
            if (on && sid == L"S-1-5-4") f.interactive = true;
        }
    }
    if (const auto r = token_info(token, TokenRestrictedSids); !r.empty())
        f.restricted = reinterpret_cast<const TOKEN_GROUPS*>(r.data())->GroupCount > 0;
    return f;
}

// One fact per line. `lookup_names` asks the account database for the user's name; leave it
// off inside audiodg.exe, where that call could block.
inline std::vector<std::wstring> describe_token(HANDLE token, bool lookup_names) {
    std::vector<std::wstring> out;
    const TokenFacts f = token_facts(token);
    std::wstring user = f.user_sid;
    if (lookup_names) {
        if (const auto u = token_info(token, TokenUser); !u.empty()) {
            wchar_t name[256] = L"", domain[256] = L"";
            DWORD n = 256, d = 256;
            SID_NAME_USE use;
            if (LookupAccountSidW(nullptr, reinterpret_cast<const TOKEN_USER*>(u.data())->User.Sid, name, &n, domain, &d, &use))
                user = std::wstring(domain) + L"\\" + name + L" (" + f.user_sid + L")";
        }
    }
    out.push_back(L"user: " + user);
    wchar_t line[256];
    std::swprintf(line, 256, L"integrity level: %ls (S-1-16-%lu)", integrity_name(f.integrity_rid), f.integrity_rid);
    out.push_back(line);
    out.push_back(std::wstring(L"elevated: ") + (f.elevated ? L"yes" : L"no") + L", Administrators group: " +
                  (f.admins_enabled ? L"enabled" : L"not enabled") + L", INTERACTIVE (S-1-5-4): " + (f.interactive ? L"yes" : L"no"));

    bool lpac_known = false, sandbox_known = false;
    const bool lpac = token_flag(token, 46 /* TokenIsLessPrivilegedAppContainer */, lpac_known);
    const bool restricted_flag = token_flag(token, 40 /* TokenIsRestricted */, sandbox_known);
    out.push_back(std::wstring(L"restricted token: ") + (f.restricted || restricted_flag ? L"yes" : L"no") + L", app container: " +
                  (f.app_container ? L"yes" : L"no") + L", less-privileged app container: " +
                  (!lpac_known ? L"unknown" : lpac ? L"yes" : L"no"));
    if (f.restricted) {
        const auto r = token_info(token, TokenRestrictedSids);
        std::wstring s = L"restricting SIDs:";
        const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(r.data());
        for (DWORD i = 0; i < groups->GroupCount; ++i) s += L" " + sid_text(groups->Groups[i].Sid);
        out.push_back(s);
    }
    // TOKEN_BNO_ISOLATION_INFORMATION: with isolation on, "Global\" names live in a private
    // directory and other processes get "not found" instead of "access denied".
    struct BnoIsolation {
        PWSTR prefix;
        BOOLEAN enabled;
    };
    const auto bno = token_info(token, 44 /* TokenBnoIsolation */);
    if (bno.size() >= sizeof(BnoIsolation)) {
        const auto* b = reinterpret_cast<const BnoIsolation*>(bno.data());
        out.push_back(std::wstring(L"named-object isolation: ") + (b->enabled ? L"yes, prefix " : L"no") +
                      (b->enabled && b->prefix ? b->prefix : L""));
    }
    std::wstring services;
    if (const auto g = token_info(token, TokenGroups); !g.empty()) {
        const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(g.data());
        for (DWORD i = 0; i < groups->GroupCount; ++i) {
            const std::wstring sid = sid_text(groups->Groups[i].Sid);
            if (sid.rfind(L"S-1-5-80-", 0) == 0) services += L" " + sid;
        }
    }
    if (!services.empty()) out.push_back(L"service SIDs:" + services);
    LUID luid{};
    std::wstring global = L"not held";
    if (LookupPrivilegeValueW(nullptr, L"SeCreateGlobalPrivilege", &luid)) {
        if (const auto p = token_info(token, TokenPrivileges); !p.empty()) {
            const auto* tp = reinterpret_cast<const TOKEN_PRIVILEGES*>(p.data());
            for (DWORD i = 0; i < tp->PrivilegeCount; ++i)
                if (tp->Privileges[i].Luid.LowPart == luid.LowPart && tp->Privileges[i].Luid.HighPart == luid.HighPart)
                    global = (tp->Privileges[i].Attributes & SE_PRIVILEGE_ENABLED) ? L"enabled" : L"held, not enabled";
        }
    }
    out.push_back(L"SeCreateGlobalPrivilege: " + global);
    return out;
}

// SDDL of an open kernel object (owner, DACL, integrity label). Needs READ_CONTROL.
inline std::wstring object_sddl(HANDLE object) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    const SECURITY_INFORMATION what = OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION;
    const DWORD r = GetSecurityInfo(object, SE_KERNEL_OBJECT, what, nullptr, nullptr, nullptr, nullptr, &sd);
    if (r != ERROR_SUCCESS) return L"unreadable, Win32 error " + std::to_wstring(r);
    LPWSTR s = nullptr;
    std::wstring out = L"?";
    if (ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1, what, &s, nullptr)) {
        out = s;
        LocalFree(s);
    }
    LocalFree(sd);
    return out;
}

// Full object-manager path, e.g. \BaseNamedObjects\ResonanceS1. Shows whether "Global\" really
// ended up in the global directory.
inline std::wstring object_path(HANDLE object) {
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query = ntdll ? reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryObject"))) : nullptr;
    if (!query) return L"?";
    struct Name {
        USHORT length;
        USHORT capacity;
        const wchar_t* text;
    };
    alignas(void*) BYTE buf[2048];
    ULONG used = 0;
    if (query(object, 1 /* ObjectNameInformation */, buf, sizeof buf, &used) < 0) return L"?";
    const auto* n = reinterpret_cast<const Name*>(buf);
    return n->text ? std::wstring(n->text, n->length / sizeof(wchar_t)) : L"(unnamed)";
}

} // namespace res::s1
