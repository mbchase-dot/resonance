# Spike S3: Can Windows report the active Bluetooth codec?

Owner: Platform Audio. Status: **done (desk research).**

## Finding
Windows has **no public API** that tells an app which A2DP codec (SBC, AAC, aptX, LDAC) is active, or its bitrate.

- Windows 11 supports SBC and AAC natively, and aptX/LDAC only where a vendor driver or newer Windows build adds them; Microsoft's Q&A answers point users to the device or vendor app to see the codec.
- The only known way to see it is an ETW trace of the Bluetooth stack: record with Microsoft's `BluetoothStack.wprp` profile in Windows Performance Recorder (needs admin), then read the `A2dpStreaming` event fields `A2dpStandardCodecId`, `A2dpVendorId` and `A2dpVendorCodecId` in WPA (method documented by Helge Klein). That is a diagnostic trace, not something an app should run in the background.

## Decision
- The device page shows **"Codec: not reported by Windows"** for Bluetooth outputs, plus the PCM format Windows exposes (usually 48 kHz/16-bit for A2DP, lower for the hands-free profile).
- We detect and warn when a Bluetooth headset drops into the hands-free (HFP) profile, because that is the common "why does it sound terrible" case and *is* visible: a separate "Headset" endpoint becomes active.
- Revisit if Microsoft adds an API. A "diagnose codec" button that runs the ETW trace once, with admin consent, could be a later feature.

## Sources
- [How to check which Bluetooth A2DP codec is used on Windows (Helge Klein)](https://helgeklein.com/blog/how-to-check-which-bluetooth-a2dp-audio-codec-is-used-on-windows/)
- [Bluetooth codecs supported in Windows 11 (Microsoft Q&A)](https://learn.microsoft.com/en-us/answers/questions/5560825/bluetooth-codecs-supported-in-windows-11)
- [Bluetooth classic audio (Microsoft)](https://learn.microsoft.com/windows-hardware/drivers/bluetooth/bluetooth-classic-audio)
