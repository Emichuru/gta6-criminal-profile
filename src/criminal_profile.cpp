// Criminal Profile: a Kerosene addon that sets Jason's and Lucia's criminal profile in GTA VI story mode.
//
// What it changes (worked out on game build 1794606036, Dec 2026):
//  - The game keeps one record per story character in a hash map that a global points to
//    (found through the code at RVA 0x2851ad2: mov rdx,[rip+X]; ...; mov eax,[rdx+0x148]; mov r14,[rdx+0x150]).
//    root+0x148: group count (low 28 bits); root+0x150: groups, 0x1710 bytes each = 16 control bytes + 16 slots of 0x170.
//    A control byte of 0x80 is an empty slot.
//  - Slot +0x000: character hash (Jason 0x257e5bac, Lucia 0x2fe5af54)
//    Slot +0x14C: criminal score (float). The story save stores this exact value per character, so it is the real one.
//    Slot +0x150: tier lock (int). 0 none, 1 forced Psycho, 2 Psycho with the cracked icon (the permanent lock).
//  - Score -> tier, tested live: 0 Professional; -27.8 and -40.25 Hardened; -45, -50, -64 Violent; -80 and lower Psycho.
//
// Everything is plain memory reads and writes on Kerosene's UI fiber; reads are guarded so a bad pointer can't crash.

#include "kerosene_addon.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "user32.lib")

namespace {

const KeroseneApiV1* g_api;

// ---- Finding the records ------------------------------------------------------------------------------------------

const uint32_t kHashJason = 0x257e5bac;
const uint32_t kHashLucia = 0x2fe5af54;
const uint32_t kRootRva = 0xA94B7A8;   // the global on build 1794606036 (checked against the code signature below)
const uint32_t kSigRva = 0x2851ad2;
const unsigned char kSig[] = {0x48, 0x8B, 0x15, 0, 0, 0, 0, 0x89, 0xCF, 0x8B, 0x82, 0x48, 0x01, 0x00, 0x00,
                              0x4C, 0x8B, 0xB2, 0x50, 0x01, 0x00, 0x00};

uintptr_t g_base;        // game image
uintptr_t g_rootSlot;    // address of the global holding the root pointer
bool g_bound, g_bindFailed;
char g_bindNote[160] = "not looked yet";

bool sigAt(const unsigned char* p) {
    for (size_t i = 0; i < sizeof kSig; i++)
        if (i < 3 || i >= 7) { if (p[i] != kSig[i]) return false; }
    return true;
}

bool safeRead(const void* at, void* out, size_t n) {
    __try { memcpy(out, at, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool safeWrite(void* at, const void* in, size_t n) {
    __try { memcpy(at, in, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void bind() {
    if (g_bound || g_bindFailed) return;
    typedef void* (*GetBaseFn)();
    HMODULE vh = GetModuleHandleW(L"ViceHook.dll");
    GetBaseFn getBase = vh ? (GetBaseFn)GetProcAddress(vh, "getGameBase") : nullptr;
    g_base = getBase ? (uintptr_t)getBase() : 0;
    if (!g_base) { snprintf(g_bindNote, sizeof g_bindNote, "ViceHook gave no game image"); return; }  // try again later

    // The fixed place first, then a scan of the image's code for the same instruction.
    const unsigned char* hit = nullptr;
    unsigned char probe[sizeof kSig];
    if (safeRead((void*)(g_base + kSigRva), probe, sizeof probe) && sigAt(probe)) hit = (const unsigned char*)(g_base + kSigRva);
    if (!hit) {
        IMAGE_DOS_HEADER dos; IMAGE_NT_HEADERS64 nt;
        if (safeRead((void*)g_base, &dos, sizeof dos) && safeRead((void*)(g_base + dos.e_lfanew), &nt, sizeof nt)) {
            const unsigned char* p = (const unsigned char*)g_base + nt.OptionalHeader.BaseOfCode;
            size_t n = nt.OptionalHeader.SizeOfCode;
            __try {
                for (size_t i = 0; i + sizeof kSig <= n; i++)
                    if (p[i] == 0x48 && p[i + 7] == 0x89 && sigAt(p + i)) { hit = p + i; break; }
            } __except (EXCEPTION_EXECUTE_HANDLER) { hit = nullptr; }
        }
    }
    if (!hit) {
        g_bindFailed = true;
        snprintf(g_bindNote, sizeof g_bindNote, "this game build isn't supported (code not found)");
        g_api->log(g_api->context, KEROSENE_LOG_ERROR, "criminal profile: code signature not found; addon does nothing");
        return;
    }
    int32_t disp; memcpy(&disp, hit + 3, 4);
    g_rootSlot = (uintptr_t)hit + 7 + disp;
    g_bound = true;
    snprintf(g_bindNote, sizeof g_bindNote, "found (root at image+0x%llX%s)", (unsigned long long)(g_rootSlot - g_base),
             g_rootSlot - g_base == kRootRva ? "" : ", moved");
    char line[200]; snprintf(line, sizeof line, "criminal profile: %s", g_bindNote);
    g_api->log(g_api->context, KEROSENE_LOG_INFO, line);
}

// The character's slot, or 0 when the story isn't loaded (or the character has no record yet).
uintptr_t findSlot(uint32_t hash) {
    bind();
    if (!g_bound) return 0;
    uintptr_t root = 0;
    if (!safeRead((void*)g_rootSlot, &root, 8) || root < 0x10000) return 0;
    uint32_t count = 0; uintptr_t groups = 0;
    if (!safeRead((void*)(root + 0x148), &count, 4) || !safeRead((void*)(root + 0x150), &groups, 8)) return 0;
    count &= 0x0fffffff;
    if (!groups || count == 0 || count > 256) return 0;
    for (uint32_t g = 0; g < count; g++) {
        uintptr_t group = groups + (uintptr_t)g * 0x1710;
        unsigned char ctrl[16];
        if (!safeRead((void*)group, ctrl, 16)) return 0;
        for (int i = 0; i < 16; i++) {
            if (ctrl[i] == 0x80) continue;
            uintptr_t slot = group + 0x10 + (uintptr_t)i * 0x170;
            uint32_t key = 0;
            if (safeRead((void*)slot, &key, 4) && key == hash) return slot;
        }
    }
    return 0;
}

// ---- Tiers --------------------------------------------------------------------------------------------------------

enum { T_PROFESSIONAL, T_HARDENED, T_VIOLENT, T_PSYCHO, T_IRREDEEMABLE, T_COUNT };
const char* const kTierNames[T_COUNT] = {"Professional", "Hardened", "Violent", "Psycho", "Irredeemable (cracked Psycho)"};
// Scores in the middle of each band seen in game; the lock value goes with them.
const float kTierScore[T_COUNT] = {0.0f, -34.0f, -56.0f, -110.0f, -150.0f};
const int32_t kTierLock[T_COUNT] = {0, 0, 0, 0, 2};

struct Character {
    const char* name;
    uint32_t hash;
    int32_t chosen;      // index into the tiers
    bool keep;           // re-apply every couple of seconds
    bool haveOriginal;   // what it was before this addon first changed it (this session)
    float originalScore;
    int32_t originalLock;
    KeroItem tierItem, keepItem, scoreItem;
    double sinceSlider;  // seconds since the user moved the score slider
    float shown;         // the bar's animated marker
    bool shownInit;
};
Character g_chars[2] = {{"Jason", kHashJason, T_HARDENED}, {"Lucia", kHashLucia, T_HARDENED}};
double g_sinceKeep;
bool g_syncing;          // true while the addon itself moves the score slider
double g_flash;          // seconds left to show the bar after a change made here

bool readChar(const Character& c, float* score, int32_t* lock) {
    uintptr_t s = findSlot(c.hash);
    return s && safeRead((void*)(s + 0x14C), score, 4) && safeRead((void*)(s + 0x150), lock, 4);
}

bool writeChar(Character& c, float score, int32_t lock) {
    uintptr_t s = findSlot(c.hash);
    if (!s) return false;
    if (!c.haveOriginal) {
        if (safeRead((void*)(s + 0x14C), &c.originalScore, 4) && safeRead((void*)(s + 0x150), &c.originalLock, 4))
            c.haveOriginal = true;
    }
    return safeWrite((void*)(s + 0x14C), &score, 4) && safeWrite((void*)(s + 0x150), &lock, 4);
}

const char* tierOf(float score, int32_t lock) {
    if (lock == 2) return "Irredeemable (cracked Psycho)";
    if (lock == 1) return "Psycho (locked by the story)";
    if (score >= -0.01f && score <= 0.01f) return "Professional";
    if (score > 0.0f) return "Professional";
    if (score < 0.0f && score > -27.0f) return "Professional or Hardened";
    if (score <= -27.0f && score >= -40.5f) return "Hardened";
    if (score < -40.5f && score > -45.0f) return "Hardened or Violent";
    if (score <= -45.0f && score >= -64.0f) return "Violent";
    if (score < -64.0f && score > -80.0f) return "Violent or Psycho";
    return "Psycho";
}

bool apply(Character& c, bool tell) {
    const int t = c.chosen;
    const bool ok = writeChar(c, kTierScore[t], kTierLock[t]);
    if (ok && tell) g_flash = 4.0;
    if (tell) {
        char text[160];
        if (ok) snprintf(text, sizeof text, "%s is now %s", c.name, kTierNames[t]);
        else snprintf(text, sizeof text, "%s: load your story first (no record yet)", c.name);
        g_api->notify(g_api->context, text);
    }
    return ok;
}


// ---- On-screen bar ------------------------------------------------------------------------------------------------
// ViceHook draws a 2D overlay over the game (0..1 of the window, origin top left). Looked up by name so the addon
// still loads (without the bar) on a ViceHook that lacks them.
typedef void (*DrawRectFn)(float, float, float, float, uint32_t);
typedef void (*DrawTextFn)(const char*, float, float, float, uint32_t, int);
struct VhPadState { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
typedef BOOL (*GetPadFn)(VhPadState*);
DrawRectFn g_drawRect; DrawTextFn g_drawText; GetPadFn g_getPad;
// XInput read directly as well, in case ViceHook's pad reader doesn't see the pad.
struct XState { DWORD packet; WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
typedef DWORD (WINAPI* XInputGetStateFn)(DWORD, XState*);
XInputGetStateFn g_xinput;

// PlayStation pads that larp reads itself over HID (XInput and ViceHook don't see them): read the same input reports
// on a shared handle. Windows gives every open handle its own copy, so larp is not affected.
// Reads are overlapped and polled from the tick (no reader thread, so a plugin reload can always unload this DLL).
// Only the device search runs on a short-lived thread, every few seconds while no pad is open.
volatile LONG g_hidButtons = 0;    // XINPUT-style bits (0x0002 = d-pad down) from the PlayStation pad
char g_hidNote[96] = "no PlayStation pad yet";
volatile LONG g_searching = 0;     // a search thread is running
volatile LONG g_searchDone = 0;    // it finished: g_foundPath holds the pad's path, or is empty
wchar_t g_foundPath[1024];
double g_sinceSearch = 100.0;
HANDLE g_dev = INVALID_HANDLE_VALUE;
bool g_dualsense, g_pending;
USHORT g_inLen;
OVERLAPPED g_ov;
unsigned char g_buf[600];

WORD hatToXinput(int hat) {
    switch (hat & 0x0F) {
        case 0: return 0x0001; case 1: return 0x0001 | 0x0008; case 2: return 0x0008; case 3: return 0x0002 | 0x0008;
        case 4: return 0x0002; case 5: return 0x0002 | 0x0004; case 6: return 0x0004; case 7: return 0x0001 | 0x0004;
        default: return 0;
    }
}

bool isPlayStationPad(HANDLE h, USHORT* pid, USHORT* inLen) {
    HIDD_ATTRIBUTES at{}; at.Size = sizeof at;
    if (!HidD_GetAttributes(h, &at) || at.VendorID != 0x054C) return false;
    if (at.ProductID != 0x0CE6 && at.ProductID != 0x0DF2 && at.ProductID != 0x05C4 && at.ProductID != 0x09CC) return false;
    PHIDP_PREPARSED_DATA pp = nullptr; HIDP_CAPS caps{};
    if (!HidD_GetPreparsedData(h, &pp)) return false;
    HidP_GetCaps(pp, &caps); HidD_FreePreparsedData(pp);
    *pid = at.ProductID; *inLen = caps.InputReportByteLength;
    return caps.InputReportByteLength != 0;
}

DWORD WINAPI searchThread(void*) {
    g_foundPath[0] = 0;
    GUID hidGuid; HidD_GetHidGuid(&hidGuid);
    HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA ifd{}; ifd.cbSize = sizeof ifd;
        for (DWORD i = 0; !g_foundPath[0] && SetupDiEnumDeviceInterfaces(set, nullptr, &hidGuid, i, &ifd); i++) {
            DWORD need = 0; SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
            if (!need || need > 4096) continue;
            alignas(8) char store[4096]; auto* det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)store;
            det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, need, nullptr, nullptr)) continue;
            HANDLE h = CreateFileW(det->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            USHORT pid, len;
            if (isPlayStationPad(h, &pid, &len) && wcslen(det->DevicePath) < 1023) wcscpy_s(g_foundPath, det->DevicePath);
            CloseHandle(h);
        }
        SetupDiDestroyDeviceInfoList(set);
    }
    InterlockedExchange(&g_searchDone, 1);
    InterlockedExchange(&g_searching, 0);
    // This thread holds its own reference to the DLL (taken in pollHid) and gives it back as it ends.
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&searchThread, &self);
    FreeLibraryAndExitThread(self, 0);
}

void closeHid(const char* note) {
    if (g_dev != INVALID_HANDLE_VALUE) {
        if (g_pending) { CancelIoEx(g_dev, &g_ov); DWORD n; GetOverlappedResult(g_dev, &g_ov, &n, TRUE); }
        CloseHandle(g_dev);
    }
    if (g_ov.hEvent) { CloseHandle(g_ov.hEvent); g_ov.hEvent = nullptr; }
    g_dev = INVALID_HANDLE_VALUE; g_pending = false;
    InterlockedExchange(&g_hidButtons, 0);
    if (note) snprintf(g_hidNote, sizeof g_hidNote, "%s", note);
}

void parseReport(DWORD got) {
    int at = -1;   // the byte whose low nibble is the d-pad
    if (g_dualsense) {
        if (g_buf[0] == 0x31 && got >= 11) at = 9;          // Bluetooth, full report
        else if (g_buf[0] == 0x01 && got >= 64) at = 8;     // USB
        else if (g_buf[0] == 0x01 && got >= 8) at = 5;      // Bluetooth, simple report
    } else {
        if (g_buf[0] == 0x11 && got >= 10) at = 7;          // DS4 Bluetooth
        else if (g_buf[0] == 0x01 && got >= 8) at = 5;      // DS4 USB / simple
    }
    if (at >= 0) InterlockedExchange(&g_hidButtons, hatToXinput(g_buf[at]));
}

void pollHid(double dt) {
    if (g_dev == INVALID_HANDLE_VALUE) {
        if (g_searchDone) {
            InterlockedExchange(&g_searchDone, 0);
            if (g_foundPath[0]) {
                HANDLE h = CreateFileW(g_foundPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
                USHORT pid = 0, len = 0;
                if (h != INVALID_HANDLE_VALUE && isPlayStationPad(h, &pid, &len)) {
                    g_dev = h; g_inLen = len < sizeof g_buf ? len : (USHORT)sizeof g_buf;
                    g_dualsense = pid == 0x0CE6 || pid == 0x0DF2;
                    g_ov = OVERLAPPED{}; g_ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                    snprintf(g_hidNote, sizeof g_hidNote, "%s found", g_dualsense ? "DualSense" : "DualShock 4");
                } else if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            }
        }
        g_sinceSearch += dt;
        if (g_dev == INVALID_HANDLE_VALUE && !g_searching && g_sinceSearch > 5.0) {
            g_sinceSearch = 0;
            HMODULE self = nullptr;   // the search thread's own reference
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&searchThread, &self)) {
                InterlockedExchange(&g_searching, 1);
                HANDLE t = CreateThread(nullptr, 0, searchThread, nullptr, 0, nullptr);
                if (t) CloseHandle(t); else { InterlockedExchange(&g_searching, 0); FreeLibrary(self); }
            }
        }
        return;
    }
    for (int n = 0; n < 16; n++) {   // take every report that has arrived since the last frame
        DWORD got = 0;
        if (!g_pending) {
            ResetEvent(g_ov.hEvent);
            if (ReadFile(g_dev, g_buf, g_inLen, &got, &g_ov)) { parseReport(got); continue; }
            if (GetLastError() != ERROR_IO_PENDING) { closeHid("PlayStation pad lost, looking again"); return; }
            g_pending = true;
        }
        if (!HasOverlappedIoCompleted(&g_ov)) return;
        g_pending = false;
        if (!GetOverlappedResult(g_dev, &g_ov, &got, FALSE)) { closeHid("PlayStation pad lost, looking again"); return; }
        parseReport(got);
    }
}

WORD g_lastVh, g_lastX, g_lastPs;
WORD padButtons() {
    WORD b = 0; g_lastVh = 0; g_lastX = 0;
    g_lastPs = (WORD)g_hidButtons; b |= g_lastPs;
    if (g_getPad) { VhPadState p{}; if (g_getPad(&p)) { g_lastVh = p.buttons; b |= p.buttons; } }
    if (g_xinput) for (DWORD i = 0; i < 4; i++) { XState x{}; if (g_xinput(i, &x) == 0) { g_lastX |= x.buttons; b |= x.buttons; } }
    return b;
}
void KEROSENE_CALL showPad(void*, char* out, uint32_t cap) {
    padButtons();
    snprintf(out, cap, "%s  PS %04X  ViceHook %04X  XInput %04X%s", g_hidNote, g_lastPs, g_lastVh, g_lastX,
             (g_lastVh | g_lastX | g_lastPs) & 0x0002 ? "  (down held)" : "");
}

enum { SHOW_DPAD, SHOW_ALWAYS, SHOW_OFF, SHOW_COUNT };
const char* const kShowNames[SHOW_COUNT] = {"With D-pad Down", "Always", "Off"};
int32_t g_showMode = SHOW_DPAD;
double g_heldFor;        // how long D-pad right has been held
double g_clock;

// The bar runs from Psycho on the left to Professional on the right.
const float kBarMin = -100.0f, kBarMax = 0.0f;
struct Zone { float from, to; uint32_t rgb; const char* name; };
// Edges between tiers: Professional/Hardened somewhere in 0..-27.8 (drawn at -14), Hardened/Violent in -40.25..-45,
// Violent/Psycho in -64..-80.
const Zone kZones[4] = {
    {-100.0f, -72.0f, 0xE0303Cu, "PSYCHO"},
    {-72.0f, -42.5f, 0xFF7A3Cu, "VIOLENT"},
    {-42.5f, -14.0f, 0xE85DB8u, "HARDENED"},
    {-14.0f, 0.0f, 0x3FE0D0u, "PROFESSIONAL"},
};

float barX(float score) {
    float t = (score - kBarMin) / (kBarMax - kBarMin);
    return t < 0 ? 0 : (t > 1 ? 1 : t);
}
uint32_t rgba(uint32_t rgb, uint32_t a) { return (rgb << 8) | (a & 0xFF); }

void drawBar(Character& c, float y, double dt, uint32_t alpha) {
    float score; int32_t lock;
    if (!readChar(c, &score, &lock)) return;
    if (!c.shownInit) { c.shown = score; c.shownInit = true; }
    const float k = (float)(dt * 6.0); c.shown += (score - c.shown) * (k > 1 ? 1 : k);

    const float w = 0.30f, h = 0.010f, x = 0.5f - w / 2;
    const uint32_t A = alpha;
    // backing plate
    g_drawRect(x - 0.012f, y - 0.034f, w + 0.024f, 0.066f, rgba(0x0B0712, A * 170 / 255));
    g_drawRect(x - 0.012f, y - 0.034f, w + 0.024f, 0.002f, rgba(0xFF4FA3, A * 200 / 255));
    // tier zones (dim) and the part the marker has reached from the right (bright)
    const float mx = barX(c.shown);
    for (const Zone& z : kZones) {
        const float a = barX(z.from), b = barX(z.to);
        g_drawRect(x + a * w, y, (b - a) * w - 0.0015f, h, rgba(z.rgb, A * 70 / 255));
        const float lo = a > mx ? a : mx;
        if (b > lo) g_drawRect(x + lo * w, y, (b - lo) * w - 0.0015f, h, rgba(z.rgb, A * 235 / 255));
    }
    // marker: a tall bar with a badge carrying the initial
    const bool locked = lock != 0;
    const uint32_t mark = locked ? 0xE0303Cu : 0xFFFFFFu;
    g_drawRect(x + mx * w - 0.0015f, y - 0.008f, 0.003f, h + 0.016f, rgba(mark, A));
    g_drawRect(x + mx * w - 0.009f, y - 0.031f, 0.018f, 0.022f, rgba(0x0B0712, A));
    g_drawRect(x + mx * w - 0.009f, y - 0.031f, 0.018f, 0.0015f, rgba(mark, A));
    char ini[2] = {c.name[0], 0};
    g_drawText(ini, x + mx * w, y - 0.0305f, 0.019f, rgba(mark, A), 1);
    // labels
    char line[160];
    g_drawText(c.name, x, y - 0.027f, 0.016f, rgba(0xFFFFFF, A * 220 / 255), 0);
    snprintf(line, sizeof line, "%s  %.0f", tierOf(score, lock), score);
    if (lock == 2) snprintf(line, sizeof line, "IRREDEEMABLE  (locked)");
    else if (lock == 1) snprintf(line, sizeof line, "PSYCHO  (locked)");
    g_drawText(line, x + w, y - 0.027f, 0.016f, rgba(locked ? 0xFF6B6B : 0xFFFFFF, A * 220 / 255), 2);
    g_drawText("PSYCHO", x, y + 0.013f, 0.012f, rgba(0xE0303C, A * 160 / 255), 0);
    g_drawText("PROFESSIONAL", x + w, y + 0.013f, 0.012f, rgba(0x3FE0D0, A * 160 / 255), 2);
}


// ---- The sleek bar (images) ----------------------------------------------------------------------------------------
// Images in <data dir>\bar\: track.png (1084x78: a 1040x34 capsule with 22 px of shadow around it), fill.png (1016x14),
// tier0..4.png (176x176 badges: the game's tier icons with a soft shadow). Falls back to the plain bar without them.
typedef int (*CreateTextureFn)(const char*);
typedef void (*DrawImageFn)(int, float, float, float, float, float);
CreateTextureFn g_createTexture; DrawImageFn g_drawImage;
typedef void (*NativeInitFn)(uint64_t); typedef void (*NativePushFn)(uint64_t); typedef uint64_t* (*NativeCallFn)();
NativeInitFn g_nInit; NativePushFn g_nPush; NativeCallFn g_nCall;
int g_texTrack = -1, g_texFill = -1, g_texTier[5] = {-1, -1, -1, -1, -1};
bool g_texTried;
float g_winW = 1920, g_winH = 1080; double g_sinceWin = 10;
enum { WHO_PLAYING, WHO_JASON, WHO_LUCIA, WHO_BOTH, WHO_COUNT };
const char* const kWhoNames[WHO_COUNT] = {"Who I'm Playing", "Jason", "Lucia", "Both"};
int32_t g_who = WHO_PLAYING;
const uint64_t kJasonModel = 0xFBF1DAE41545B75Dull;   // GET_ENTITY_MODEL of the player while playing Jason
int g_playing = 0; double g_sincePlaying = 10; uint64_t g_lastModel;
double g_fade;   // 0..1

void loadTextures() {
    if (g_texTried || !g_createTexture) return;
    g_texTried = true;
    char dir[600];
    if (!KEROSENE_API_HAS(g_api, get_data_dir) || g_api->get_data_dir(g_api->context, dir, sizeof dir) != KEROSENE_OK) return;
    char p[700];
    snprintf(p, sizeof p, "%sbar\\track.png", dir); g_texTrack = g_createTexture(p);
    snprintf(p, sizeof p, "%sbar\\fill.png", dir); g_texFill = g_createTexture(p);
    for (int i = 0; i < 5; i++) { snprintf(p, sizeof p, "%sbar\\tier%d.png", dir, i); g_texTier[i] = g_createTexture(p); }
    char l[160]; snprintf(l, sizeof l, "bar images: track %d fill %d tiers %d %d %d %d %d", g_texTrack, g_texFill,
                          g_texTier[0], g_texTier[1], g_texTier[2], g_texTier[3], g_texTier[4]);
    g_api->log(g_api->context, KEROSENE_LOG_INFO, l);
}
bool haveImages() {
    if (g_texTrack < 0 || g_texFill < 0 || !g_drawImage) return false;
    for (int t : g_texTier) if (t < 0) return false;
    return true;
}

BOOL CALLBACK findGameWindow(HWND h, LPARAM lp) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
    RECT r; if (!GetClientRect(h, &r)) return TRUE;
    float* best = (float*)lp;
    if ((float)(r.right * r.bottom) > best[0] * best[1]) { best[0] = (float)r.right; best[1] = (float)r.bottom; }
    return TRUE;
}
void updateWindowSize(double dt) {
    g_sinceWin += dt; if (g_sinceWin < 1.0) return; g_sinceWin = 0;
    float best[2] = {0, 0}; EnumWindows(findGameWindow, (LPARAM)best);
    if (best[0] > 200 && best[1] > 200) { g_winW = best[0]; g_winH = best[1]; }
}
void updatePlaying(double dt) {
    g_sincePlaying += dt; if (g_sincePlaying < 1.0 || !g_nInit || !g_nPush || !g_nCall) return; g_sincePlaying = 0;
    g_nInit(0x6471F11FF69D8A77ull);              // PLAYER_PED_ID
    uint64_t* r = g_nCall(); if (!r) return;
    uint64_t e0 = r[0], e1 = r[1];
    if (!e0 && !e1) return;
    g_nInit(0x6DEF2C9A2589560Cull);              // GET_ENTITY_MODEL(ped)
    g_nPush(e0); g_nPush(e1);
    r = g_nCall(); if (!r) return;
    uint64_t model = r[0];
    if (model != g_lastModel) {
        g_lastModel = model;
        char l[96]; snprintf(l, sizeof l, "player model %016llX", (unsigned long long)model);
        g_api->log(g_api->context, KEROSENE_LOG_INFO, l);
    }
    g_playing = model == kJasonModel ? 0 : 1;
}

int tierIndex(float score, int32_t lock) {
    if (lock == 2) return 4;
    if (lock == 1) return 3;
    if (score > -14.0f) return 0;
    if (score > -42.5f) return 1;
    if (score > -72.0f) return 2;
    return 3;
}
const char* const kTierCaps[5] = {"PROFESSIONAL", "HARDENED", "VIOLENT", "PSYCHO", "IRREDEEMABLE"};

// px -> fraction helpers
inline float fx(float px) { return px / g_winW; }
inline float fy(float px) { return px / g_winH; }

void drawFancy(Character& c, float centerYpx, double dt, float a) {
    float score; int32_t lock;
    if (!readChar(c, &score, &lock)) return;
    if (!c.shownInit) { c.shown = score; c.shownInit = true; }
    const float k = (float)(dt * 7.0); c.shown += (score - c.shown) * (k > 1 ? 1 : k);
    const int tier = tierIndex(score, lock);
    static int lastTier[2] = {-1, -1}; static double pop[2];
    const int ci = &c == &g_chars[0] ? 0 : 1;
    if (tier != lastTier[ci]) { if (lastTier[ci] >= 0) pop[ci] = 0.35; lastTier[ci] = tier; }
    if (pop[ci] > 0) pop[ci] -= dt;

    const float trackW = g_winH * 0.74f, trackH = trackW * 78.0f / 1084.0f;
    const float tx = (g_winW - trackW) / 2, ty = centerYpx - trackH / 2;
    g_drawImage(g_texTrack, fx(tx), fy(ty), fx(trackW), fy(trackH), a);
    const float fillW = trackW * 1016.0f / 1084.0f, fillH = fillW * 14.0f / 1016.0f;
    const float fx0 = (g_winW - fillW) / 2, fy0 = centerYpx - fillH / 2;
    g_drawImage(g_texFill, fx(fx0), fy(fy0), fx(fillW), fy(fillH), a);

    float t = -c.shown / 100.0f; t = t < 0 ? 0 : (t > 1 ? 1 : t);
    if (lock == 2) t = 1.0f;
    const float mx = fx0 + fillW * t;
    float iconW = g_winH * 0.082f;
    if (pop[ci] > 0) iconW *= 1.0f + 0.28f * (float)(pop[ci] / 0.35);
    g_drawImage(g_texTier[tier], fx(mx - iconW / 2), fy(centerYpx - iconW * 0.52f), fx(iconW), fy(iconW), a);

    const uint32_t A = (uint32_t)(a * 255);
    const float txt = 0.0185f;
    const float labelY = centerYpx + iconW * 0.36f;
    g_drawText(kTierCaps[tier], fx(mx + 1.5f), fy(labelY + 1.5f), txt, (0x000000u << 8) | (A * 170 / 255), 1);
    g_drawText(kTierCaps[tier], fx(mx), fy(labelY), txt, (0xFFFFFFu << 8) | (A * 240 / 255), 1);
}

void drawOverlay(double dt) {
    if (!g_drawRect || !g_drawText) return;
    if (KEROSENE_API_HAS(g_api, get_state) && (g_api->get_state(g_api->context) & KEROSENE_STATE_CLEAN_MODE)) return;
    const WORD btn = padButtons();
    const bool held = (btn & 0x0002) != 0;  // XINPUT_GAMEPAD_DPAD_DOWN
    static WORD lastLogged = 0xFFFF; static int logged = 0;
    if (btn != lastLogged && logged < 3) {   // a short trail in ViceHook.log, to see which reader sees the pad
        char l[160]; snprintf(l, sizeof l, "pad: ps %04X vicehook %04X xinput %04X (%s)", g_lastPs, g_lastVh, g_lastX, g_hidNote);
        g_api->log(g_api->context, KEROSENE_LOG_INFO, l); lastLogged = btn; logged++;
    }
    g_heldFor = held ? g_heldFor + dt : 0;
    if (g_showMode == SHOW_DPAD && held) g_flash = 10.0;   // stays up for 10 s after D-pad down, then fades
    if (g_flash > 0) g_flash -= dt;
    bool show = g_flash > 0 || (g_showMode == SHOW_ALWAYS) || (g_showMode == SHOW_DPAD && g_heldFor > 0.15);
    if (g_showMode == SHOW_OFF && g_flash <= 0) show = false;
    // fade in quickly, fade out slowly over the last second
    double target = show ? 1.0 : 0.0;
    if (show && g_flash > 0 && g_flash < 1.0 && g_showMode != SHOW_ALWAYS && !(g_heldFor > 0.15)) target = g_flash;
    g_fade += (target - g_fade) * (dt * (target > g_fade ? 10.0 : 6.0) > 1 ? 1 : dt * (target > g_fade ? 10.0 : 6.0));
    if (g_fade < 0.01) return;
    loadTextures(); updateWindowSize(dt); updatePlaying(dt);
    bool drawJ = g_who == WHO_JASON || g_who == WHO_BOTH || (g_who == WHO_PLAYING && g_playing == 0);
    bool drawL = g_who == WHO_LUCIA || g_who == WHO_BOTH || (g_who == WHO_PLAYING && g_playing == 1);
    if (haveImages()) {
        float y = g_winH * 0.085f;
        if (drawJ) { drawFancy(g_chars[0], y, dt, (float)g_fade); y += g_winH * 0.095f; }
        if (drawL) drawFancy(g_chars[1], y, dt, (float)g_fade);
    } else {
        uint32_t alpha = (uint32_t)(255 * g_fade);
        float y = 0.075f;
        if (drawJ) { drawBar(g_chars[0], y, dt, alpha); y += 0.075f; }
        if (drawL) drawBar(g_chars[1], y, dt, alpha);
    }
}

// ---- Menu callbacks -----------------------------------------------------------------------------------------------

void KEROSENE_CALL showNow(void* user, char* out, uint32_t cap) {
    const Character& c = *(const Character*)user;
    float score; int32_t lock;
    if (!readChar(c, &score, &lock)) { snprintf(out, cap, g_bindFailed ? "unsupported game build" : "story not loaded"); return; }
    snprintf(out, cap, "%s (%.1f)", tierOf(score, lock), score);
}

void KEROSENE_CALL onTier(void* user, int32_t index) {
    Character& c = *(Character*)user;
    if (index < 0 || index >= T_COUNT) return;
    c.chosen = index;
}

void KEROSENE_CALL onApply(void* user) { apply(*(Character*)user, true); }

void KEROSENE_CALL onKeep(void* user, int32_t on) {
    Character& c = *(Character*)user;
    c.keep = on != 0;
    if (c.keep) apply(c, false);
}

void KEROSENE_CALL onRestore(void* user) {
    Character& c = *(Character*)user;
    char text[160];
    if (!c.haveOriginal) { snprintf(text, sizeof text, "%s: nothing to undo this session", c.name); g_api->notify(g_api->context, text); return; }
    if (c.keep) { c.keep = false; g_api->item_set_toggle(g_api->context, c.keepItem, 0); }
    uintptr_t s = findSlot(c.hash);
    if (s && safeWrite((void*)(s + 0x14C), &c.originalScore, 4) && safeWrite((void*)(s + 0x150), &c.originalLock, 4))
        snprintf(text, sizeof text, "%s is back to %s (%.1f)", c.name, tierOf(c.originalScore, c.originalLock), c.originalScore);
    else snprintf(text, sizeof text, "%s: load your story first", c.name);
    g_api->notify(g_api->context, text);
}

void KEROSENE_CALL onScore(void* user, float value) {
    if (g_syncing) return;   // the addon showing the real score, not the user
    Character& c = *(Character*)user;
    float score; int32_t lock;
    if (!readChar(c, &score, &lock)) return;
    if (score == value && lock == 0) return;   // nothing to change (also when the addon itself syncs the slider)
    c.sinceSlider = 0;
    if (c.keep) { c.keep = false; g_api->item_set_toggle(g_api->context, c.keepItem, 0); }
    if (writeChar(c, value, 0)) g_flash = 3.0;
}

void KEROSENE_CALL onShowMode(void*, int32_t index) { if (index >= 0 && index < SHOW_COUNT) g_showMode = index; }
void KEROSENE_CALL onPreview(void*) { g_flash = 6.0; }
void KEROSENE_CALL onWho(void*, int32_t index) { if (index >= 0 && index < WHO_COUNT) g_who = index; }

void KEROSENE_CALL onBindInfo(void*, char* out, uint32_t cap) { snprintf(out, cap, "%s", g_bindNote); }

void KEROSENE_CALL onTick(void*, double dt) {
    pollHid(dt);
    drawOverlay(dt);
    for (Character& c : g_chars) {
        c.sinceSlider += dt;
        float score; int32_t lock;
        // keep the slider showing the real score, except right after the user moved it
        if (c.scoreItem && c.sinceSlider > 1.0 && fmodf((float)g_clock, 0.5f) < (float)dt && readChar(c, &score, &lock)) {
            float s2 = score < -150.0f ? -150.0f : (score > 20.0f ? 20.0f : score);
            g_syncing = true;
            g_api->item_set_float(g_api->context, c.scoreItem, s2);
            g_syncing = false;
        }
    }
    g_clock += dt;
    g_sinceKeep += dt;
    if (g_sinceKeep < 2.0) return;
    g_sinceKeep = 0;
    for (Character& c : g_chars) {
        if (!c.keep) continue;
        float score; int32_t lock;
        if (!readChar(c, &score, &lock)) continue;  // story not loaded: try again later
        if (score != kTierScore[c.chosen] || lock != kTierLock[c.chosen]) apply(c, false);
    }
}

void KEROSENE_CALL onEffectsOff(void*, const KeroEventV1*) {
    for (Character& c : g_chars)
        if (c.keep) { c.keep = false; g_api->item_set_toggle(g_api->context, c.keepItem, 0); }
}

void addCharacter(KeroMenu page, Character& c) {
    void* x = g_api->context;
    char label[96], desc[400];
    g_api->add_header(x, page, c.name);
    snprintf(label, sizeof label, "%s Now", c.name);
    snprintf(desc, sizeof desc, "%s's criminal profile and score as the game has it right now (lower is worse).", c.name);
    g_api->add_info(x, page, label, desc, showNow, &c);

    snprintf(label, sizeof label, "%s Tier", c.name);
    snprintf(desc, sizeof desc,
             "Pick a tier, then use Apply. Irredeemable is the permanent story lock (Psycho with a cracked icon); "
             "this addon can take it off again.");
    c.tierItem = g_api->add_list(x, page, label, desc, kTierNames, T_COUNT, c.chosen, onTier, &c);
    g_api->item_set_saved(x, c.tierItem, 1);

    snprintf(label, sizeof label, "Apply to %s", c.name);
    snprintf(desc, sizeof desc, "Sets %s's criminal profile to the tier above now. It goes into your next save.", c.name);
    g_api->add_action(x, page, label, desc, onApply, &c);

    snprintf(label, sizeof label, "%s Score", c.name);
    snprintf(desc, sizeof desc,
             "Slide %s's score directly (lower is worse): about 0 Professional, -28 to -40 Hardened, -45 to -64 Violent, "
             "-80 and below Psycho. Takes off any story lock. The bar shows where it lands.", c.name);
    c.scoreItem = g_api->add_float(x, page, label, desc, 0.0f, -150.0f, 20.0f, 1.0f, "%.0f", onScore, &c);

    snprintf(label, sizeof label, "Keep %s's Tier", c.name);
    snprintf(desc, sizeof desc,
             "On: holds the tier you picked, putting it back every couple of seconds if the game moves it "
             "(kills, stealth, story). Off: the game takes over again from there.");
    c.keepItem = g_api->add_toggle(x, page, label, desc, 0, onKeep, &c);
    g_api->item_set_saved(x, c.keepItem, 1);

    snprintf(label, sizeof label, "Undo %s", c.name);
    snprintf(desc, sizeof desc, "Puts back the score %s had before this addon first changed it this session.", c.name);
    g_api->add_action(x, page, label, desc, onRestore, &c);
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_DETACH && !reserved) closeHid(nullptr);
    return TRUE;
}

extern "C" {

KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_info(KeroseneAddonInfoV1* out) {
    out->abi_major = KEROSENE_ADDON_ABI_MAJOR;
    out->abi_minor = KEROSENE_ADDON_ABI_MINOR;
    snprintf(out->id, sizeof out->id, "emichuru.criminalprofile");
    snprintf(out->name, sizeof out->name, "Criminal Profile");
    snprintf(out->version, sizeof out->version, "2.2.0");
    return KEROSENE_OK;
}

KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_init(const KeroseneApiV1* api) {
    if (api->abi_major != KEROSENE_ADDON_ABI_MAJOR) return KEROSENE_UNSUPPORTED_ABI;
    g_api = api;
    void* x = api->context;
    if (HMODULE vh = GetModuleHandleW(L"ViceHook.dll")) {
        g_drawRect = (DrawRectFn)GetProcAddress(vh, "drawRect");
        g_drawText = (DrawTextFn)GetProcAddress(vh, "drawText");
        g_getPad = (GetPadFn)GetProcAddress(vh, "getPadState");
        g_createTexture = (CreateTextureFn)GetProcAddress(vh, "createTexture");
        g_drawImage = (DrawImageFn)GetProcAddress(vh, "drawImage");
        g_nInit = (NativeInitFn)GetProcAddress(vh, "nativeInit");
        g_nPush = (NativePushFn)GetProcAddress(vh, "nativePush64");
        g_nCall = (NativeCallFn)GetProcAddress(vh, "nativeCall");
    }
    HMODULE xi = LoadLibraryW(L"xinput1_4.dll");
    if (!xi) xi = LoadLibraryW(L"xinput9_1_0.dll");
    if (xi) g_xinput = (XInputGetStateFn)GetProcAddress(xi, "XInputGetState");
    const KeroMenu page = api->menu_create(x, "Criminal Profile");
    if (!page) return KEROSENE_ERROR;
    addCharacter(page, g_chars[0]);
    addCharacter(page, g_chars[1]);
    api->add_header(x, page, "Profile Bar");
    const KeroItem show = api->add_list(x, page, "Show Bar", "When the on-screen profile bar appears. It also shows for a few seconds after a change made here.",
                                        kShowNames, SHOW_COUNT, SHOW_DPAD, onShowMode, nullptr);
    api->item_set_saved(x, show, 1);
    api->add_action(x, page, "Preview Bar", "Shows the bar for a few seconds.", onPreview, nullptr);
    api->add_info(x, page, "Pad Check", "The pad buttons the addon sees right now (hold D-pad down to test).", showPad, nullptr);
    api->add_header(x, page, "About");
    api->add_info(x, page, "Game Data", "Whether the addon found the characters' records in this game build.", onBindInfo, nullptr);
    api->register_tick(x, onTick, nullptr);
    if (KEROSENE_API_HAS(api, subscribe)) api->subscribe(x, KEROSENE_EVENT_EFFECTS_OFF, onEffectsOff, nullptr);
    return KEROSENE_OK;
}

KEROSENE_EXPORT void KEROSENE_CALL kerosene_addon_shutdown(void) { closeHid(nullptr); }

}
