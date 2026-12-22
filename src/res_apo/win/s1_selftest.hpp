#pragma once
#include <string>

namespace res::s1 {

// Checks of the tool's own logic. Changes nothing outside HKCU\Software\ResonanceS1Selftest and
// a temporary file, both deleted at the end. Returns the number of failed checks.
int selftest();

// Loads the APO DLL into this process (not into the audio engine), creates it aggregated like
// audiodg.exe does, and feeds it silence-free blocks for `seconds`, so `s1tool userread` has
// something to read. Shows that DLL and tool agree; says nothing about Windows' audio engine.
int host_apo(const std::wstring& dll, unsigned seconds);

} // namespace res::s1
