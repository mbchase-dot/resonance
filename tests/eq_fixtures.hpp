#pragma once
// Equalizer files in the exact shape of real ones (FIX-UI). The layouts come from the
// sources named above each file; the numbers were made up for these tests.

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace res::test {

// AutoEQ "<headphone> ParametricEQ.txt". Format: write_eqapo_parametric_eq() in
// https://github.com/jaakkopasanen/AutoEq/blob/master/autoeq/frequency_response.py
// (preamp with 1 decimal, whole Hz, gain with 1 decimal, Q with 2; "\n" line ends) and the
// files under results/ in that repository: ten filters, the shelves at 105 Hz and 10 kHz.
inline const char* const kAutoEqParametric =
    "Preamp: -7.3 dB\n"
    "Filter 1: ON LSC Fc 105 Hz Gain 7.1 dB Q 0.70\n"
    "Filter 2: ON PK Fc 7450 Hz Gain 4.6 dB Q 1.87\n"
    "Filter 3: ON PK Fc 163 Hz Gain -2.8 dB Q 0.62\n"
    "Filter 4: ON PK Fc 2310 Hz Gain -3.4 dB Q 2.45\n"
    "Filter 5: ON PK Fc 41 Hz Gain 0.9 dB Q 3.12\n"
    "Filter 6: ON HSC Fc 10000 Hz Gain -2.6 dB Q 0.70\n"
    "Filter 7: ON PK Fc 912 Hz Gain 1.3 dB Q 1.08\n"
    "Filter 8: ON PK Fc 3985 Hz Gain -0.7 dB Q 5.98\n"
    "Filter 9: ON PK Fc 5630 Hz Gain 1.5 dB Q 4.41\n"
    "Filter 10: ON PK Fc 548 Hz Gain -0.4 dB Q 2.20\n";

// AutoEQ "<headphone> GraphicEQ.txt". Format: eqapo_graphic_eq() in the same file: one line,
// no line end, whole Hz at 20 * 1.0563^n below 20 kHz (127 points), gain with 1 decimal.
inline std::string autoeq_graphic() {
    std::string out = "GraphicEQ: ";
    int last = 0;
    for (double x = 20.0; x < 20000.0; x *= 1.0563) {
        const int f = static_cast<int>(x);
        if (f == last) continue;
        const int tenths = static_cast<int>(std::lround(-35.0 + 30.0 * std::sin(std::log(x) * 1.7)));
        if (last != 0) out += "; ";
        out += std::to_string(f) + " -" + std::to_string(-tenths / 10) + "." + std::to_string(-tenths % 10);
        last = f;
    }
    return out;
}

// A Room EQ Wizard filter export on a PC with decimal commas. Equalizer APO installs two of
// these, example.txt and demo.txt; the layout is theirs, including the thousands points in
// "8.000 Hz" and the "H z" typing error:
// https://github.com/mirror/equalizerapo/tree/master/Setup/config
inline const char* const kRewExport =
    "Filter Settings file\r\n"
    "\r\n"
    "Room EQ V5,01\r\n"
    "Dated: 03.11.2025 19:22:07\r\n"
    "\r\n"
    "Notes:Living room, left speaker\r\n"
    "\r\n"
    "Equaliser: Generic\r\n"
    "No measurement\r\n"
    "Filter  1: ON  PK       Fc    43,5 Hz  Gain  -8,5 dB  Q  4,20\r\n"
    "Filter  2: ON  Modal    Fc      72H z  Gain  -5,0 dB  Q  6,35  T60 target   300 ms\r\n"
    "Filter  3: ON  LP       Fc  14.500 Hz\r\n"
    "Filter  4: ON  HPQ      Fc    18,0 Hz  Q  0,600\r\n"
    "Filter  5: ON  HS       Fc   3.150 Hz  Gain  -2,0 dB\r\n"
    "Filter  6: ON  LS 12dB  Fc   1.250 Hz  Gain  -1,5 dB\r\n"
    "Filter  7: ON  HS 6dB   Fc   9.000 Hz  Gain   3,5 dB\r\n"
    "Filter  8: ON  NO       Fc     100 Hz\r\n"
    "Filter  9: ON  AP       Fc     650 Hz  Q  0,707\r\n"
    "Filter 10: OFF None   \r\n"
    "Filter 11: ON  None   \r\n"
    "\r\n";

// An Equalizer APO config.txt that uses most of its commands, written as in the examples of
// https://sourceforge.net/p/equalizerapo/wiki/Configuration%20reference/
inline const char* const kApoConfig =
    "Device: High Definition Audio Device Speakers; Benchmark\r\n"                // 1
    "#All lines below will only be applied to the specified device\r\n"           // 2
    "Preamp: -5.5 db\r\n"                                                         // 3
    "Include: example.txt\r\n"                                                    // 4
    "Filter  1: ON  PK       Fc     62 Hz   Gain  -4.0 dB  Q 6.00\r\n"            // 5
    "Filter  2: ON  PEQ      Fc     240 Hz  Gain   1.5 dB  BW Oct 0.333\r\n"      // 6
    "\r\n"                                                                        // 7
    "Channel: L\r\n"                                                              // 8
    "#Additional preamp for left channel\r\n"                                     // 9
    "Preamp: -2 dB\r\n"                                                           // 10
    "Filter  1: ON  LS       Fc     350 Hz  Gain   3.0 dB\r\n"                    // 11
    "Channel: 2 C\r\n"                                                            // 12
    "Filter  1: ON  HP       Fc     35 Hz\r\n"                                    // 13
    "Channel: all\r\n"                                                            // 14
    "GraphicEQ: 25 4; 40 3.5; 63 2; 100 0.5; 160 0; 250 0; 16000 2\r\n"           // 15
    "Copy: L=L+0.4*R R=R+0.4*L\r\n"                                               // 16
    "Convolution: room.wav\r\n"                                                   // 17
    "Delay: 12.5 ms\r\n"                                                          // 18
    "Eval: linGain = 0.7\r\n"                                                     // 19
    "Filter: ON PK Fc 1200 Hz Gain `20*log10(linGain)` dB Q 8.0\r\n"              // 20
    "If: sampleRate == 44100\r\n"                                                 // 21
    "\tFilter: ON PK Fc 90 Hz Gain 9 dB Q 2\r\n"                                  // 22
    "Else:\r\n"                                                                   // 23
    "\tFilter: ON PK Fc 95 Hz Gain 8 dB Q 2\r\n"                                  // 24
    "EndIf:\r\n"                                                                  // 25
    "Filter: ON IIR Order 2 Coefficients 0.04 0.08 0.04 1.25 -1.85 0.75\r\n"      // 26
    "Filter: ON HSC 9 dB Fc 7000 Hz Gain -2.5 dB\r\n"                             // 27
    "\r\n"                                                                        // 28
    "Device: Microphone\r\n"                                                      // 29
    "#From here, the lines only apply to microphone devices\r\n"                  // 30
    "Preamp: 12 dB\r\n"                                                           // 31
    "Filter: ON  NO       Fc     50 Hz\r\n";                                      // 32

// The same text with other line ends or in another encoding.
inline std::string with_crlf(std::string_view lf) {
    std::string out;
    for (const char c : lf) {
        if (c == '\n') out += '\r';
        out += c;
    }
    return out;
}
inline std::string as_utf16(std::string_view ascii, bool big_endian) {
    std::string out = big_endian ? "\xFE\xFF" : "\xFF\xFE";
    for (const char c : ascii) {
        if (big_endian) out += '\0';
        out += c;
        if (!big_endian) out += '\0';
    }
    return out;
}

} // namespace res::test
