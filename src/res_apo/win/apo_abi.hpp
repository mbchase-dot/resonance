#pragma once
// Audio processing object (APO) ABI, declared here because MinGW ships no
// audioenginebaseapo.h / audiomediatype.h. Layouts and IIDs match the Windows SDK
// (checked against the SDK IDL and two independent bindings).
//
// These interfaces MUST stay at namespace scope, never in an anonymous namespace:
// GCC at -O3 turned calls on an anonymous-namespace COM interface into
// __cxa_pure_virtual (see docs/spikes/S2-format-set.md).

#include <windows.h>
#include <unknwn.h>
#include <audioapotypes.h>
#include <mmreg.h>

namespace res::apo {

using HNSTIME_T = LONGLONG;

enum ApoFlag : UINT32 {
    kApoFlagNone = 0x00,
    kApoFlagInplace = 0x01,
    kApoFlagSamplesPerFrameMustMatch = 0x02,
    kApoFlagFramesPerSecondMustMatch = 0x04,
    kApoFlagBitsPerSampleMustMatch = 0x08,
    kApoFlagDefault = 0x0E,
};

// Values from audioenginebaseapo.idl.
constexpr HRESULT kApoErrFormatNotSupported = static_cast<HRESULT>(0x887D0003L); // APOERR_FORMAT_NOT_SUPPORTED
constexpr HRESULT kApoErrAlreadyLocked = static_cast<HRESULT>(0x887D000AL);      // APOERR_APO_LOCKED
constexpr HRESULT kApoErrNotLocked = static_cast<HRESULT>(0x887D0006L);          // APOERR_ALREADY_UNLOCKED

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, defined here to avoid initguid ordering issues.
inline constexpr GUID kSubtypeIeeeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

struct UncompressedAudioFormat {
    GUID guidFormatType;
    DWORD dwSamplesPerFrame;
    DWORD dwBytesPerSampleContainer;
    DWORD dwValidBitsPerSample;
    FLOAT fFramesPerSecond;
    DWORD dwChannelMask;
};

struct IResAudioMediaType : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE IsCompressedFormat(BOOL* compressed) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsEqual(IResAudioMediaType* other, DWORD* flags) = 0;
    virtual const WAVEFORMATEX* STDMETHODCALLTYPE GetAudioFormat() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetUncompressedAudioFormat(UncompressedAudioFormat* fmt) = 0;
};

struct ApoConnectionDescriptor {
    INT32 Type; // APO_CONNECTION_BUFFER_TYPE
    UINT_PTR pBuffer;
    UINT32 u32MaxFrameCount;
    IResAudioMediaType* pFormat;
    UINT32 u32Signature;
};

struct ApoRegProperties {
    CLSID clsid;
    UINT32 Flags;
    WCHAR szFriendlyName[256];
    WCHAR szCopyrightInfo[256];
    UINT32 u32MajorVersion;
    UINT32 u32MinorVersion;
    UINT32 u32MinInputConnections;
    UINT32 u32MaxInputConnections;
    UINT32 u32MinOutputConnections;
    UINT32 u32MaxOutputConnections;
    UINT32 u32MaxInstances;
    UINT32 u32NumAPOInterfaces;
    IID iidAPOInterfaceList[1];
};

struct IResAudioProcessingObject : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Reset() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetLatency(HNSTIME_T* time) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRegistrationProperties(ApoRegProperties** props) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(UINT32 cbDataSize, BYTE* pbyData) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsInputFormatSupported(IResAudioMediaType* opposite, IResAudioMediaType* requested,
                                                             IResAudioMediaType** supported) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsOutputFormatSupported(IResAudioMediaType* opposite, IResAudioMediaType* requested,
                                                              IResAudioMediaType** supported) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetInputChannelCount(UINT32* count) = 0;
};

struct IResAudioProcessingObjectRT : public IUnknown {
    virtual void STDMETHODCALLTYPE APOProcess(UINT32 numIn, APO_CONNECTION_PROPERTY** in, UINT32 numOut,
                                              APO_CONNECTION_PROPERTY** out) = 0;
    virtual UINT32 STDMETHODCALLTYPE CalcInputFrames(UINT32 outFrames) = 0;
    virtual UINT32 STDMETHODCALLTYPE CalcOutputFrames(UINT32 inFrames) = 0;
};

struct IResAudioProcessingObjectConfiguration : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE LockForProcess(UINT32 numIn, ApoConnectionDescriptor** in, UINT32 numOut,
                                                     ApoConnectionDescriptor** out) = 0;
    virtual HRESULT STDMETHODCALLTYPE UnlockForProcess() = 0;
};

struct IResAudioSystemEffects : public IUnknown {};

struct IResAudioSystemEffects2 : public IResAudioSystemEffects {
    virtual HRESULT STDMETHODCALLTYPE GetEffectsList(GUID** ids, UINT* count, HANDLE event) = 0;
};


// IIDs (MinGW has no __declspec(uuid)); use iid_of<T>() instead of __uuidof.
template <typename T> const IID& iid_of();
template <> inline const IID& iid_of<IResAudioMediaType>() { static const IID v = {0x4E997F73, 0xB71F, 0x4798, {0x87, 0x3B, 0xED, 0x7D, 0xFC, 0xF1, 0x5B, 0x4D}}; return v; }
template <> inline const IID& iid_of<IResAudioProcessingObject>() { static const IID v = {0xFD7F2B29, 0x24D0, 0x4b5c, {0xB1, 0x77, 0x59, 0x2C, 0x39, 0xF9, 0xCA, 0x10}}; return v; }
template <> inline const IID& iid_of<IResAudioProcessingObjectRT>() { static const IID v = {0x9E1D6A6D, 0xDDBC, 0x4E95, {0xA4, 0xC7, 0xAD, 0x64, 0xBA, 0x37, 0x84, 0x6C}}; return v; }
template <> inline const IID& iid_of<IResAudioProcessingObjectConfiguration>() { static const IID v = {0x0E5ED805, 0xABA6, 0x49c3, {0x8F, 0x9A, 0x2B, 0x8C, 0x88, 0x9C, 0x4F, 0xA8}}; return v; }
template <> inline const IID& iid_of<IResAudioSystemEffects>() { static const IID v = {0x5FA00F27, 0xADD6, 0x499a, {0x8A, 0x9D, 0x6B, 0x98, 0x52, 0x1F, 0xA7, 0x5B}}; return v; }
template <> inline const IID& iid_of<IResAudioSystemEffects2>() { static const IID v = {0xBAFE99D2, 0x7436, 0x44CE, {0x9E, 0x0E, 0x4D, 0x89, 0xAF, 0xBF, 0xFF, 0x56}}; return v; }

// What the audio engine passes to IAudioProcessingObject::Initialize for an APO that
// implements IAudioSystemEffects2 (audioenginebaseapo.idl, APOInitSystemEffects2).
struct ApoInitSystemEffects2 {
    UINT32 cbSize;
    CLSID clsid;
    void* pAPOEndpointProperties;
    void* pAPOSystemEffectsProperties;
    void* pReserved;
    void* pDeviceCollection;
    UINT nSoftwareIoDeviceInCollection;
    UINT nSoftwareIoConnectorIndex;
    GUID AudioProcessingMode;
    BOOL InitializeForDiscoveryOnly;
};
static_assert(sizeof(ApoInitSystemEffects2) == 88 || sizeof(void*) != 8, "must match the SDK layout on x64");

// One mailbox per kind of reader. A user process writes `value`; the APO copies it back as
// value ^ kEchoKey, so a correct echo can only come from the APO.
struct S1Mailbox {
    volatile LONG value;
    volatile LONG echo;
    volatile LONG64 echo_at_call; // process_calls when the APO first saw this value
};

// Shared-memory block the S1 test APO publishes (spike S1: can audiodg's APO create a
// section that a normal user process can open, read and write?).
struct S1Shared {
    static constexpr UINT32 kMagic = 0x31535252; // "RRS1"
    static constexpr UINT32 kVersion = 2;
    static constexpr LONG kEchoKey = 0x5A5AA5A5;
    static constexpr UINT32 kMailboxes = 3; // 0: child of s1tool run3, 1: low-integrity check, 2: started by hand
    UINT32 magic;
    UINT32 version;
    DWORD pid;
    UINT32 channels;
    UINT32 sample_rate;
    UINT32 lock_count;
    volatile LONG64 process_calls;
    volatile LONG64 frames;
    volatile LONG64 silent_calls;
    float last_peak_in;
    float last_peak_out;
    float gain;
    UINT32 reserved;
    S1Mailbox mail[kMailboxes];
};
static_assert(sizeof(S1Shared) == 64 + 16 * S1Shared::kMailboxes, "the layout is shared between two binaries");

inline constexpr wchar_t kS1SectionGlobal[] = L"Global\\ResonanceS1";

// Access rights on the section, written out because each bit is a decision
// (docs/spikes/S1-apo.md, "Who may open the section").
//   kS1OwnerAccess: what CreateFileMapping(PAGE_READWRITE) asks for when the section already
//     exists, i.e. what a second APO instance needs: standard rights, query, map read, map write.
//   kS1UserAccess: map read, map write, and read the security descriptor. No WRITE_DAC,
//     WRITE_OWNER, DELETE, execute or resize.
inline constexpr DWORD kS1OwnerAccess = 0xF0007;
inline constexpr DWORD kS1UserAccess = 0x20006;
//   LS = LocalService, the account audiodg.exe runs as. IU = users logged on at this PC
//   (not Everyone, not network logons, not services; app containers need their own ACE).
//   Label: medium, no write-up, so low-integrity processes of the same user cannot write.
inline constexpr wchar_t kS1Dacl[] = L"D:P(A;;0xf0007;;;LS)(A;;0x20006;;;IU)";
inline constexpr wchar_t kS1Label[] = L"S:(ML;;NW;;;ME)";

// {6B5E8D2C-7A1F-4C3B-9E4D-52A1B0C7F311}
inline constexpr CLSID kS1Clsid = {0x6b5e8d2c, 0x7a1f, 0x4c3b, {0x9e, 0x4d, 0x52, 0xa1, 0xb0, 0xc7, 0xf3, 0x11}};
inline constexpr wchar_t kS1ClsidString[] = L"{6B5E8D2C-7A1F-4C3B-9E4D-52A1B0C7F311}";

} // namespace res::apo
