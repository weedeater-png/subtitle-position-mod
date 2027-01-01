// SubtitlePosition.asi - Live vertical subtitle position adjuster for GTA VI (ViceHook 0.14+)
//
// Hooks RAGE's uiSubtitlesStack layout arrangement so all subtitles (dialogue, closed captions,
// and on-screen translations) shift smoothly up or down without disturbing objective lines,
// with a live ViceMenu settings page (F4 -> Plugins -> Subtitle Position) and INI persistence.

#include "main.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

// ---------------------------------------------------------------------------
// Configuration & defaults (1080p UI virtual coordinates; + = UP, - = DOWN)
// ---------------------------------------------------------------------------
constexpr int kMinOffsetPx = -100;
constexpr int kMaxOffsetPx = 700;
constexpr int kStepPx = 5;

struct Preset {
    const char* name;
    int offsetPx;
};

constexpr Preset kPresets[] = {
    {"Very Low (-55 px)", -55},
    {"Low (-30 px)",      -30},
    {"Default (0 px)",      0},
    {"Raised (+80 px)",    80},
    {"Higher (+180 px)",  180},
    {"Center (+380 px)",  380},
    {"Top (+620 px)",     620},
};
constexpr int kPresetCount = static_cast<int>(sizeof(kPresets) / sizeof(kPresets[0]));

// ---------------------------------------------------------------------------
// RAGE UI layout structures (verified on Xbox Series build 1.0.2.1)
// ---------------------------------------------------------------------------
struct UiRect {
    float x;
    float y;
    float w;
    float h;
};

constexpr size_t kControlParentOffset = 0x70;
constexpr int kMaxParentWalk = 32;

using FnSubtitlesCtor = void* (*)(void* self);
using FnControlDtorBase = void (*)(void* self);
using FnControlArrange = void (*)(void* self, const UiRect* finalRect);
using FnMovieUpdateLayout = void (*)(void* movie);
using FnInvalidateArrange = void (*)(void* control);

// ---------------------------------------------------------------------------
// Byte patterns (verified unique count == 1 in game_scarlett_master.exe 1.0.2.1)
// ---------------------------------------------------------------------------
constexpr const char* kPatSubtitlesCtor =
    "56 48 83 EC 20 48 89 CE E8 ? ? ? ? "
    "48 8D 05 ? ? ? ? 48 8D 0D ? ? ? ? 48 8D 15 ? ? ? ? "
    "C5 F8 57 C0 48 89 06 48 89 4E 08 48 8D 0D ? ? ? ? "
    "48 89 56 10 48 8D 15 ? ? ? ? 48 89 F0 48 89 4E 18 "
    "48 8D 0D ? ? ? ? 48 89 56 20 48 89 4E 28 "
    "C5 F8 11 86 C0 01 00 00";

constexpr const char* kPatControlArrange =
    "56 57 55 53 48 83 EC 28 80 B9 55 01 00 00 01 0F 85 ? ? ? ? "
    "48 8B 01 48 89 D7 48 89 CE FF 90 A0 00 00 00 84 C0 0F 84 ? ? ? ? "
    "8B 9E 48 01 00 00";

constexpr const char* kPatMovieUpdateLayout =
    "56 57 48 83 EC 28 48 89 CE E8 ? ? ? ? 84 C0 74 33 "
    "48 89 F1 E8 ? ? ? ? C5 FB 10 86 00 02 00 00 "
    "48 8D 54 24 20 48 89 F1 48 8D BE F8 01 00 00";

constexpr const char* kPatInvalidateArrange =
    "56 48 83 EC 20 48 89 CE 48 8B 49 70 BA 00 08 00 00 "
    "E8 ? ? ? ? F0 81 8E 48 01 00 00 00 0C 00 00 "
    "48 89 F1 48 8B 06 48 83 C4 20 5E 48 FF A0 88 01 00 00";

constexpr const char* kPatControlDtorBase =
    "56 57 53 48 83 EC 30 48 8D 05 02 76 B7 00 48 8D 15 53 79 B7 00";

// ---------------------------------------------------------------------------
// Global state
// ---------------------------------------------------------------------------
HMODULE g_module = nullptr;
wchar_t g_iniPath[MAX_PATH] = {};

std::atomic<bool> g_enabled{true};
std::atomic<int> g_offsetPx{0};
std::atomic<bool> g_autoPreview{true};
std::atomic<bool> g_needsRelayout{false};

SRWLOCK g_uiLock = SRWLOCK_INIT;
void* g_subtitlesVtable = nullptr;
void* g_subtitlesStack = nullptr;
void* g_subtitlesMovie = nullptr;
std::atomic<void*> g_subtitlesStackFast{nullptr};
std::atomic<void*> g_subtitlesMovieFast{nullptr};

FnSubtitlesCtor g_origCtor = nullptr;
FnControlDtorBase g_origDtorBase = nullptr;
FnControlArrange g_origArrange = nullptr;
FnMovieUpdateLayout g_origUpdateLayout = nullptr;
FnInvalidateArrange g_fnInvalidateArrange = nullptr;

int g_hookCtor = 0;
int g_hookDtorBase = 0;
int g_hookArrange = 0;
int g_hookUpdateLayout = 0;
bool g_hooksReady = false;

int g_menuPage = 0;
int g_itemEnabled = -1;
int g_itemSlider = -1;
int g_itemPreset = -1;
int g_itemAutoPreview = -1;

uint32_t g_previewHandle = 0;
ULONGLONG g_previewUntilMs = 0;

// ---------------------------------------------------------------------------
// Helpers: logging & INI persistence
// ---------------------------------------------------------------------------
void logFmt(const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    logLine(buf);
}

int clampSnapOffset(int px) {
    px = std::clamp(px, kMinOffsetPx, kMaxOffsetPx);
    // Align to kStepPx so ViceMenu slider index math stays exact.
    int delta = px - kMinOffsetPx;
    delta = ((delta + kStepPx / 2) / kStepPx) * kStepPx;
    return std::clamp(kMinOffsetPx + delta, kMinOffsetPx, kMaxOffsetPx);
}

int findClosestPreset(int px) {
    int best = 2;  // Default (0 px)
    int bestDist = 1000000;
    for (int i = 0; i < kPresetCount; ++i) {
        int d = px >= kPresets[i].offsetPx ? (px - kPresets[i].offsetPx) : (kPresets[i].offsetPx - px);
        if (d < bestDist) {
            bestDist = d;
            best = i;
        }
    }
    return best;
}

void buildIniPath() {
    wchar_t path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(g_module, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        wcscpy_s(g_iniPath, L"SubtitlePosition.ini");
        return;
    }
    wchar_t* dot = wcsrchr(path, L'.');
    wchar_t* slash = wcsrchr(path, L'\\');
    if (dot && (!slash || dot > slash)) {
        *dot = L'\0';
    }
    wcscat_s(path, L".ini");
    wcscpy_s(g_iniPath, path);
}

void loadConfig() {
    buildIniPath();
    int en = GetPrivateProfileIntW(L"SubtitlePosition", L"Enabled", 1, g_iniPath);
    int off = GetPrivateProfileIntW(L"SubtitlePosition", L"OffsetY", 0, g_iniPath);
    int prev = GetPrivateProfileIntW(L"SubtitlePosition", L"AutoPreview", 1, g_iniPath);
    g_enabled.store(en != 0, std::memory_order_relaxed);
    g_offsetPx.store(clampSnapOffset(off), std::memory_order_relaxed);
    g_autoPreview.store(prev != 0, std::memory_order_relaxed);
}

void saveConfig() {
    wchar_t buf[32];
    swprintf_s(buf, L"%d", g_enabled.load(std::memory_order_relaxed) ? 1 : 0);
    WritePrivateProfileStringW(L"SubtitlePosition", L"Enabled", buf, g_iniPath);
    swprintf_s(buf, L"%d", g_offsetPx.load(std::memory_order_relaxed));
    WritePrivateProfileStringW(L"SubtitlePosition", L"OffsetY", buf, g_iniPath);
    swprintf_s(buf, L"%d", g_autoPreview.load(std::memory_order_relaxed) ? 1 : 0);
    WritePrivateProfileStringW(L"SubtitlePosition", L"AutoPreview", buf, g_iniPath);
}

// ---------------------------------------------------------------------------
// UI thread hooks
// ---------------------------------------------------------------------------
void* walkRootMovie(void* control) {
    void* cur = control;
    for (int depth = 0; depth < kMaxParentWalk && cur != nullptr; ++depth) {
        void* parent = nullptr;
        if (!memRead(static_cast<const uint8_t*>(cur) + kControlParentOffset, &parent, sizeof(parent))) {
            break;
        }
        if (parent == nullptr) {
            return cur;
        }
        cur = parent;
    }
    return cur;
}

void* hkSubtitlesCtor(void* self) {
    void* ret = g_origCtor(self);
    if (self != nullptr) {
        AcquireSRWLockExclusive(&g_uiLock);
        g_subtitlesStack = self;
        g_subtitlesStackFast.store(self, std::memory_order_release);
        ReleaseSRWLockExclusive(&g_uiLock);
    }
    return ret;
}

void hkControlDtorBase(void* self) {
    if (self != nullptr &&
        (self == g_subtitlesStackFast.load(std::memory_order_relaxed) ||
         self == g_subtitlesMovieFast.load(std::memory_order_relaxed))) {
        AcquireSRWLockExclusive(&g_uiLock);
        if (self == g_subtitlesStack) {
            g_subtitlesStack = nullptr;
            g_subtitlesStackFast.store(nullptr, std::memory_order_release);
        }
        if (self == g_subtitlesMovie) {
            g_subtitlesMovie = nullptr;
            g_subtitlesMovieFast.store(nullptr, std::memory_order_release);
        }
        ReleaseSRWLockExclusive(&g_uiLock);
    }
    g_origDtorBase(self);
}

void hkControlArrange(void* self, const UiRect* finalRect) {
    if (self != nullptr && g_subtitlesVtable != nullptr && *reinterpret_cast<void* const*>(self) == g_subtitlesVtable) {
        if (self != g_subtitlesStackFast.load(std::memory_order_relaxed) ||
            g_subtitlesMovieFast.load(std::memory_order_relaxed) == nullptr) {
            void* root = walkRootMovie(self);
            AcquireSRWLockExclusive(&g_uiLock);
            g_subtitlesStack = self;
            g_subtitlesStackFast.store(self, std::memory_order_release);
            if (root != nullptr) {
                g_subtitlesMovie = root;
                g_subtitlesMovieFast.store(root, std::memory_order_release);
            }
            ReleaseSRWLockExclusive(&g_uiLock);
        }

        if (finalRect != nullptr && g_enabled.load(std::memory_order_relaxed)) {
            int offset = g_offsetPx.load(std::memory_order_relaxed);
            if (offset != 0) {
                UiRect adjusted = *finalRect;
                // In RAGE UI layout coordinates, negative Y moves upward.
                adjusted.y -= static_cast<float>(offset);
                g_origArrange(self, &adjusted);
                return;
            }
        }
    }
    g_origArrange(self, finalRect);
}

void hkMovieUpdateLayout(void* movie) {
    if (movie != nullptr &&
        g_needsRelayout.load(std::memory_order_acquire) &&
        movie == g_subtitlesMovieFast.load(std::memory_order_acquire)) {
        AcquireSRWLockShared(&g_uiLock);
        void* stack = (g_subtitlesMovie == movie) ? g_subtitlesStack : nullptr;
        if (stack != nullptr && g_fnInvalidateArrange != nullptr) {
            g_needsRelayout.store(false, std::memory_order_release);
            g_fnInvalidateArrange(stack);
        }
        ReleaseSRWLockShared(&g_uiLock);
    }
    g_origUpdateLayout(movie);
}

// ---------------------------------------------------------------------------
// Pattern resolution & hook installation
// ---------------------------------------------------------------------------
void* findUnique(const char* name, const char* pattern) {
    int count = 0;
    void* addr = patternFind(pattern, &count);
    if (!addr || count != 1) {
        logFmt("SubtitlePosition: pattern '%s' failed (addr=%p count=%d)", name, addr, count);
        return nullptr;
    }
    return addr;
}

bool installHooks() {
    void* ctorAddr = findUnique("uiSubtitlesStack_ctor", kPatSubtitlesCtor);
    void* arrangeAddr = findUnique("fwuiControl_Arrange", kPatControlArrange);
    void* updateAddr = findUnique("UIMovieView_UpdateLayout", kPatMovieUpdateLayout);
    void* invalAddr = findUnique("fwuiControl_InvalidateArrange", kPatInvalidateArrange);
    void* dtorAddr = findUnique("fwuiControl_dtor_base", kPatControlDtorBase);

    if (!ctorAddr || !arrangeAddr || !updateAddr || !invalAddr || !dtorAddr) {
        return false;
    }

    // Extract uiSubtitlesStack vtable pointer from `lea rax, [rip+disp32]` at ctor+0x0D:
    // 48 8D 05 <disp32> (instruction length = 7 bytes)
    const auto* ctorBytes = static_cast<const uint8_t*>(ctorAddr);
    uint8_t leaOp[3] = {};
    int32_t disp32 = 0;
    if (!memRead(ctorBytes + 0x0D, leaOp, sizeof(leaOp)) ||
        leaOp[0] != 0x48 || leaOp[1] != 0x8D || leaOp[2] != 0x05 ||
        !memRead(ctorBytes + 0x10, &disp32, sizeof(disp32))) {
        logLine("SubtitlePosition: failed to decode uiSubtitlesStack vtable address");
        return false;
    }
    g_subtitlesVtable = const_cast<uint8_t*>(ctorBytes + 0x0D + 7 + disp32);
    g_fnInvalidateArrange = reinterpret_cast<FnInvalidateArrange>(invalAddr);

    // Expected prologue bytes for safety verification in hookInstall.
    static constexpr uint8_t kExpCtor[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE};
    static constexpr uint8_t kExpArrange[] = {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28};
    static constexpr uint8_t kExpUpdate[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCE};
    static constexpr uint8_t kExpDtor[] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30};

    g_hookCtor = hookInstall(g_module, ctorAddr, reinterpret_cast<void*>(&hkSubtitlesCtor),
                             reinterpret_cast<void**>(&g_origCtor), kExpCtor, sizeof(kExpCtor));
    g_hookDtorBase = hookInstall(g_module, dtorAddr, reinterpret_cast<void*>(&hkControlDtorBase),
                                 reinterpret_cast<void**>(&g_origDtorBase), kExpDtor, sizeof(kExpDtor));
    g_hookArrange = hookInstall(g_module, arrangeAddr, reinterpret_cast<void*>(&hkControlArrange),
                                reinterpret_cast<void**>(&g_origArrange), kExpArrange, sizeof(kExpArrange));
    g_hookUpdateLayout = hookInstall(g_module, updateAddr, reinterpret_cast<void*>(&hkMovieUpdateLayout),
                                     reinterpret_cast<void**>(&g_origUpdateLayout), kExpUpdate, sizeof(kExpUpdate));

    if (!g_hookCtor || !g_hookDtorBase || !g_hookArrange || !g_hookUpdateLayout) {
        logFmt("SubtitlePosition: hookInstall failed (ctor=%d dtor=%d arrange=%d update=%d)",
               g_hookCtor, g_hookDtorBase, g_hookArrange, g_hookUpdateLayout);
        if (g_hookUpdateLayout) hookRemove(g_hookUpdateLayout), g_hookUpdateLayout = 0;
        if (g_hookArrange) hookRemove(g_hookArrange), g_hookArrange = 0;
        if (g_hookDtorBase) hookRemove(g_hookDtorBase), g_hookDtorBase = 0;
        if (g_hookCtor) hookRemove(g_hookCtor), g_hookCtor = 0;
        return false;
    }

    g_hooksReady = true;
    logFmt("SubtitlePosition: hooks installed (vtable=%p, enabled=%d, offset=%d px)",
           g_subtitlesVtable, g_enabled.load() ? 1 : 0, g_offsetPx.load());
    return true;
}

void removeHooks() {
    if (g_hookUpdateLayout) hookRemove(g_hookUpdateLayout), g_hookUpdateLayout = 0;
    if (g_hookArrange) hookRemove(g_hookArrange), g_hookArrange = 0;
    if (g_hookDtorBase) hookRemove(g_hookDtorBase), g_hookDtorBase = 0;
    if (g_hookCtor) hookRemove(g_hookCtor), g_hookCtor = 0;
    g_hooksReady = false;
}

// ---------------------------------------------------------------------------
// Live preview & menu callbacks (script thread)
// ---------------------------------------------------------------------------
void triggerRelayout() {
    g_needsRelayout.store(true, std::memory_order_release);
}

void showPreviewSubtitle(bool forceRefresh) {
    ULONGLONG now = GetTickCount64();
    if (!forceRefresh && g_previewHandle != 0 && now < g_previewUntilMs) {
        // Existing preview subtitle is still on screen; relayout moves it live without flicker.
        return;
    }
    if (g_previewHandle != 0) {
        hudSubtitleClear(g_previewHandle);
        g_previewHandle = 0;
    }
    const bool en = g_enabled.load(std::memory_order_relaxed);
    const int px = g_offsetPx.load(std::memory_order_relaxed);
    char msg[160];
    if (!en || px == 0) {
        std::snprintf(msg, sizeof(msg), "Subtitle position preview (Default: 0 px)");
    } else if (px > 0) {
        std::snprintf(msg, sizeof(msg), "Subtitle position preview (+%d px higher)", px);
    } else {
        std::snprintf(msg, sizeof(msg), "Subtitle position preview (%d px lower)", px);
    }
    uint32_t h = hudSubtitle(msg, 6000);
    if (h != 0) {
        g_previewHandle = h;
        g_previewUntilMs = now + 5500;
    }
}

void applyOffset(int newPx, bool syncSlider, bool syncPreset, bool allowAutoPreview) {
    int snapped = clampSnapOffset(newPx);
    g_offsetPx.store(snapped, std::memory_order_relaxed);
    saveConfig();
    triggerRelayout();

    if (syncSlider && g_menuPage > 0 && g_itemSlider >= 0) {
        menuItemSet(g_menuPage, g_itemSlider, snapped);
    }
    if (syncPreset && g_menuPage > 0 && g_itemPreset >= 0) {
        menuItemSet(g_menuPage, g_itemPreset, findClosestPreset(snapped));
    }
    if (allowAutoPreview && g_autoPreview.load(std::memory_order_relaxed)) {
        // If no stack captured yet (e.g. after hot-reload), spawning preview also captures it!
        showPreviewSubtitle(g_subtitlesStackFast.load(std::memory_order_relaxed) == nullptr);
    }
}

void onToggleEnabled(int, int, int value, void*) {
    g_enabled.store(value != 0, std::memory_order_relaxed);
    saveConfig();
    triggerRelayout();
    if (g_autoPreview.load(std::memory_order_relaxed)) {
        showPreviewSubtitle(true);
    }
}

void onSliderOffset(int, int, int value, void*) {
    if (!g_enabled.load(std::memory_order_relaxed)) {
        g_enabled.store(true, std::memory_order_relaxed);
        if (g_menuPage > 0 && g_itemEnabled >= 0) {
            menuItemSet(g_menuPage, g_itemEnabled, 1);
        }
    }
    applyOffset(value, /*syncSlider=*/false, /*syncPreset=*/true, /*allowAutoPreview=*/true);
}

void onChoicePreset(int, int, int value, void*) {
    if (value < 0 || value >= kPresetCount) return;
    if (!g_enabled.load(std::memory_order_relaxed)) {
        g_enabled.store(true, std::memory_order_relaxed);
        if (g_menuPage > 0 && g_itemEnabled >= 0) {
            menuItemSet(g_menuPage, g_itemEnabled, 1);
        }
    }
    applyOffset(kPresets[value].offsetPx, /*syncSlider=*/true, /*syncPreset=*/false, /*allowAutoPreview=*/true);
}

void onNudgeUp(int, int, int, void*) {
    if (!g_enabled.load(std::memory_order_relaxed)) {
        g_enabled.store(true, std::memory_order_relaxed);
        if (g_menuPage > 0 && g_itemEnabled >= 0) {
            menuItemSet(g_menuPage, g_itemEnabled, 1);
        }
    }
    applyOffset(g_offsetPx.load(std::memory_order_relaxed) + 50, true, true, true);
}

void onNudgeDown(int, int, int, void*) {
    if (!g_enabled.load(std::memory_order_relaxed)) {
        g_enabled.store(true, std::memory_order_relaxed);
        if (g_menuPage > 0 && g_itemEnabled >= 0) {
            menuItemSet(g_menuPage, g_itemEnabled, 1);
        }
    }
    applyOffset(g_offsetPx.load(std::memory_order_relaxed) - 50, true, true, true);
}

void onPreviewSubtitle(int, int, int, void*) {
    triggerRelayout();
    showPreviewSubtitle(true);
}

void onClearPreview(int, int, int, void*) {
    if (g_previewHandle != 0) {
        hudSubtitleClear(g_previewHandle);
        g_previewHandle = 0;
        g_previewUntilMs = 0;
    }
}

void onToggleAutoPreview(int, int, int value, void*) {
    g_autoPreview.store(value != 0, std::memory_order_relaxed);
    saveConfig();
}

void onResetDefault(int, int, int, void*) {
    g_enabled.store(true, std::memory_order_relaxed);
    if (g_menuPage > 0 && g_itemEnabled >= 0) {
        menuItemSet(g_menuPage, g_itemEnabled, 1);
    }
    applyOffset(0, true, true, true);
    showNotification("Subtitle position reset to default (0 px)");
}

void buildMenuPage() {
    g_menuPage = menuPageAdd(g_module, "Subtitle Position");
    if (g_menuPage <= 0) {
        logLine("SubtitlePosition: menuPageAdd failed");
        return;
    }

    if (!g_hooksReady) {
        VhMenuItem err{};
        err.size = sizeof(err);
        err.kind = VH_ITEM_INFO;
        err.label = "Unsupported game build (see ViceHook.log)";
        menuItemAdd(g_menuPage, &err);
        return;
    }

    {
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_TOGGLE;
        it.label = "Custom vertical position";
        it.value = g_enabled.load(std::memory_order_relaxed) ? 1 : 0;
        it.callback = &onToggleEnabled;
        g_itemEnabled = menuItemAdd(g_menuPage, &it);
    }
    {
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_SLIDER;
        it.label = "Vertical offset (px, + = up)";
        it.value = g_offsetPx.load(std::memory_order_relaxed);
        it.min = kMinOffsetPx;
        it.max = kMaxOffsetPx;
        it.step = kStepPx;
        it.callback = &onSliderOffset;
        g_itemSlider = menuItemAdd(g_menuPage, &it);
    }
    {
        std::string opts;
        for (int i = 0; i < kPresetCount; ++i) {
            if (i > 0) opts.push_back('\n');
            opts.append(kPresets[i].name);
        }
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_CHOICE;
        it.label = "Height preset";
        it.options = opts.c_str();
        it.value = findClosestPreset(g_offsetPx.load(std::memory_order_relaxed));
        it.callback = &onChoicePreset;
        g_itemPreset = menuItemAdd(g_menuPage, &it);
    }
    {
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_ACTION;
        it.label = "Move up +50 px";
        it.callback = &onNudgeUp;
        menuItemAdd(g_menuPage, &it);
    }
    {
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_ACTION;
        it.label = "Move down -50 px";
        it.callback = &onNudgeDown;
        menuItemAdd(g_menuPage, &it);
    }
    {
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_ACTION;
        it.label = "Preview subtitle";
        it.callback = &onPreviewSubtitle;
        menuItemAdd(g_menuPage, &it);
    }
    {
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_ACTION;
        it.label = "Clear preview";
        it.callback = &onClearPreview;
        menuItemAdd(g_menuPage, &it);
    }
    {
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_TOGGLE;
        it.label = "Auto-preview on change";
        it.value = g_autoPreview.load(std::memory_order_relaxed) ? 1 : 0;
        it.callback = &onToggleAutoPreview;
        g_itemAutoPreview = menuItemAdd(g_menuPage, &it);
    }
    {
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_ACTION;
        it.label = "Reset to default (0 px)";
        it.callback = &onResetDefault;
        menuItemAdd(g_menuPage, &it);
    }
    {
        VhMenuItem it{};
        it.size = sizeof(it);
        it.kind = VH_ITEM_INFO;
        it.label = "Saved automatically to SubtitlePosition.ini";
        menuItemAdd(g_menuPage, &it);
    }
}

void onUnload() {
    if (g_previewHandle != 0) {
        hudSubtitleClear(g_previewHandle);
        g_previewHandle = 0;
        g_previewUntilMs = 0;
    }
    saveConfig();
    removeHooks();
}

void scriptMain() {
    loadConfig();
    if (!installHooks()) {
        showNotification("SubtitlePosition: failed to find subtitle layout hooks (see ViceHook.log)");
    } else if (g_enabled.load(std::memory_order_relaxed) && g_offsetPx.load(std::memory_order_relaxed) != 0) {
        triggerRelayout();
    }
    buildMenuPage();

    for (;;) {
        WAIT(500);
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        g_module = module;
        scriptRegister(module, scriptMain);
        unloadHandlerRegister(module, onUnload);
    } else if (reason == DLL_PROCESS_DETACH) {
        scriptUnregister(module);
    }
    return TRUE;
}
