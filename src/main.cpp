// AC8WingManSave: UE4SS native C++ mod for Ace Combat 8.
// Adds a "Use Last Wingman Setup" option to the WINGMAN AUTOSETUP menu
// (ULiveMenuHangarSquadWidget) and persists the player's last manually
// selected wingman loadout across sorties and optionally across restarts.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr const wchar_t* kModName    = L"AC8WingManSave";
constexpr const wchar_t* kModVersion = L"1.0.0";
constexpr const wchar_t* kModDesc    = L"Saves your last manual wingman setup and adds a quick-apply option to WINGMAN AUTOSETUP.";
constexpr const wchar_t* kModAuthor  = L"AC8-WingManSave";
constexpr const wchar_t* kCmdTag     = L"AC8WMS_LastSetup";

// -----------------------------------------------------------------------------
// UE4SS CppUserModBase ABI (linked against UE4SS.dll)
// -----------------------------------------------------------------------------
} // namespace

namespace RC {
class __declspec(dllimport) CppUserModBase {
public:
    CppUserModBase();
    virtual ~CppUserModBase();
};
} // namespace RC

namespace {

// Hand-laid-out CppUserModBase wrapper matching UE4SS.dll layout:
//   +0x00 vtable
//   +0x20 std::wstring ModName
//   +0x40 std::wstring ModVersion
//   +0x60 std::wstring ModDescription
//   +0x80 std::wstring ModAuthors
struct ModObjectLayout {
    void*        vtable;
    uint8_t      basePadding[0x20 - sizeof(void*)];
    std::wstring ModName;
    std::wstring ModVersion;
    std::wstring ModDescription;
    std::wstring ModAuthors;
    uint8_t      tailPadding[0x120];
};
static_assert(offsetof(ModObjectLayout, ModName) == 0x20, "ModName offset mismatch");
static_assert(offsetof(ModObjectLayout, ModVersion) == 0x40, "ModVersion offset mismatch");
static_assert(offsetof(ModObjectLayout, ModDescription) == 0x60, "ModDescription offset mismatch");
static_assert(offsetof(ModObjectLayout, ModAuthors) == 0x80, "ModAuthors offset mismatch");

constexpr size_t kVtableSlots = 40;
void* g_modVtable[1 + kVtableSlots] = {};
long  g_instances = 0;
HMODULE g_hModule = nullptr;

// -----------------------------------------------------------------------------
// Unreal Engine minimal ABI structs
// -----------------------------------------------------------------------------
struct FString {
    wchar_t* Data = nullptr;
    int32_t  Num  = 0;
    int32_t  Max  = 0;
};

template <typename T>
struct TArray {
    T*      Data = nullptr;
    int32_t Num  = 0;
    int32_t Max  = 0;
};

struct alignas(4) FLiveHangarWingmanSetting {
    uint8_t WingmanType; // 0=None, 1=Baxter, 2=Tasha, 3=Coster, 4=Kate
    uint8_t Pad[3];
    int32_t ForceSelectedPlaneID;
    int32_t ForceSelectedSkinID;
};
static_assert(sizeof(FLiveHangarWingmanSetting) == 12, "FLiveHangarWingmanSetting must be 12 bytes");

constexpr size_t kCommandDataSize = 0x1b8;

// -----------------------------------------------------------------------------
// Config & Saved Wingman State
// -----------------------------------------------------------------------------
enum class LangMode {
    Auto,
    ZhCN,
    ZhTW,
    Ja,
    En,
};

struct ModConfig {
    LangMode     language      = LangMode::Auto;
    bool         persistToDisk = true;
    bool         showWhenEmpty = true;
    bool         debugLog      = true;
    std::wstring customLabel;
    std::wstring customDesc;
    std::wstring customEmptyDesc;
};

struct SavedWingmanSlot {
    bool                 valid      = false;
    int32_t              planeId    = -1;
    int32_t              skinId     = -1;
    int32_t              emblems[3] = { -1, -1, -1 };
    std::vector<int32_t> parts;
};

struct SavedWingmanState {
    bool             hasAnySaved = false;
    SavedWingmanSlot byPilot[5]; // index 1..4 = ELiveHangarSelectWingmanType
    SavedWingmanSlot bySlot[3];  // index 0..2 = Wingman1..Wingman3
};

std::mutex        g_stateMutex;
std::mutex        g_logMutex;
std::wstring      g_modDir;
std::wstring      g_logPath;
std::wstring      g_configPath;
std::wstring      g_savePath;
ModConfig         g_config;
SavedWingmanState g_saved;
bool              g_hooksInstalled = false;

// -----------------------------------------------------------------------------
// Logging & String Utilities
// -----------------------------------------------------------------------------
std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string TrimAscii(std::string s) {
    auto isWs = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && isWs(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isWs(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

void WriteLog(bool isDebug, const char* fmt, ...) {
    if (isDebug && !g_config.debugLog) return;
    if (g_logPath.empty()) return;

    char buf[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    std::lock_guard<std::mutex> lock(g_logMutex);
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPath.c_str(), L"a") == 0 && f) {
        fprintf(f, "[%04u-%02u-%02u %02u:%02u:%02u.%03u] %s\n",
            st.wYear, st.wMonth, st.wDay,
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            buf);
        fclose(f);
    }
}

void ResetLogFile() {
    if (g_logPath.empty()) return;
    std::lock_guard<std::mutex> lock(g_logMutex);
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPath.c_str(), L"w") == 0 && f) {
        fprintf(f, "AC8WingManSave v1.0.0 initialized\n");
        fclose(f);
    }
}

// -----------------------------------------------------------------------------
// Config & Disk Persistence
// -----------------------------------------------------------------------------
LangMode ParseLanguage(const std::string& v) {
    std::string low = v;
    for (char& c : low) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (low == "zh-cn" || low == "zh_cn" || low == "chs" || low == "sc") return LangMode::ZhCN;
    if (low == "zh-tw" || low == "zh_tw" || low == "zh-hk" || low == "cht" || low == "tc") return LangMode::ZhTW;
    if (low == "ja" || low == "jp") return LangMode::Ja;
    if (low == "en" || low == "en-us") return LangMode::En;
    return LangMode::Auto;
}

void LoadConfigFile() {
    ModConfig cfg;
    std::ifstream in(g_configPath, std::ios::binary);
    if (in.is_open()) {
        std::string section;
        std::string line;
        bool firstLine = true;
        while (std::getline(in, line)) {
            if (firstLine) {
                firstLine = false;
                if (line.size() >= 3 &&
                    static_cast<uint8_t>(line[0]) == 0xEF &&
                    static_cast<uint8_t>(line[1]) == 0xBB &&
                    static_cast<uint8_t>(line[2]) == 0xBF) {
                    line.erase(0, 3);
                }
            }
            line = TrimAscii(line);
            if (line.empty() || line[0] == ';' || line[0] == '#') continue;
            if (line.front() == '[' && line.back() == ']') {
                section = line.substr(1, line.size() - 2);
                continue;
            }
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = TrimAscii(line.substr(0, eq));
            std::string val = TrimAscii(line.substr(eq + 1));

            if (section == "General" || section.empty()) {
                if (key == "Language") cfg.language = ParseLanguage(val);
                else if (key == "PersistToDisk") cfg.persistToDisk = (val != "0" && val != "false");
                else if (key == "ShowWhenEmpty") cfg.showWhenEmpty = (val != "0" && val != "false");
                else if (key == "DebugLog") cfg.debugLog = (val != "0" && val != "false");
            } else if (section == "Text") {
                if (key == "ButtonLabel") cfg.customLabel = Utf8ToWide(val);
                else if (key == "ButtonDescription") cfg.customDesc = Utf8ToWide(val);
                else if (key == "EmptyDescription") cfg.customEmptyDesc = Utf8ToWide(val);
            }
        }
    }
    g_config = cfg;
}

std::string JoinIntVec(const std::vector<int32_t>& v) {
    std::ostringstream oss;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) oss << ',';
        oss << v[i];
    }
    return oss.str();
}

std::vector<int32_t> SplitIntVec(const std::string& s) {
    std::vector<int32_t> out;
    std::istringstream iss(s);
    std::string tok;
    while (std::getline(iss, tok, ',')) {
        tok = TrimAscii(tok);
        if (!tok.empty()) {
            out.push_back(static_cast<int32_t>(std::strtol(tok.c_str(), nullptr, 10)));
        }
    }
    return out;
}

void WriteSlotSection(std::ostream& out, const char* name, const SavedWingmanSlot& s) {
    if (!s.valid || s.planeId < 0) return;
    out << "[" << name << "]\n";
    out << "PlaneID=" << s.planeId << "\n";
    out << "SkinID=" << s.skinId << "\n";
    out << "Emblem0=" << s.emblems[0] << "\n";
    out << "Emblem1=" << s.emblems[1] << "\n";
    out << "Emblem2=" << s.emblems[2] << "\n";
    out << "Parts=" << JoinIntVec(s.parts) << "\n\n";
}

void SaveStateToDiskLocked() {
    if (!g_config.persistToDisk || g_savePath.empty()) return;
    std::wstring tmpPath = g_savePath + L".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            WriteLog(false, "ERROR: Failed to open temp save file for writing.");
            return;
        }
        out << "; AC8WingManSave persisted manual wingman setup\n\n";
        for (int p = 1; p <= 4; ++p) {
            char sec[32];
            snprintf(sec, sizeof(sec), "Pilot_%d", p);
            WriteSlotSection(out, sec, g_saved.byPilot[p]);
        }
        for (int i = 0; i < 3; ++i) {
            char sec[32];
            snprintf(sec, sizeof(sec), "Slot_%d", i);
            WriteSlotSection(out, sec, g_saved.bySlot[i]);
        }
    }
    MoveFileExW(tmpPath.c_str(), g_savePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

void LoadStateFromDiskLocked() {
    g_saved = SavedWingmanState{};
    if (!g_config.persistToDisk || g_savePath.empty()) return;

    std::ifstream in(g_savePath, std::ios::binary);
    if (!in.is_open()) return;

    SavedWingmanSlot* cur = nullptr;
    std::string line;
    while (std::getline(in, line)) {
        line = TrimAscii(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            std::string sec = line.substr(1, line.size() - 2);
            cur = nullptr;
            if (sec.rfind("Pilot_", 0) == 0) {
                int idx = std::atoi(sec.c_str() + 6);
                if (idx >= 1 && idx <= 4) cur = &g_saved.byPilot[idx];
            } else if (sec.rfind("Slot_", 0) == 0) {
                int idx = std::atoi(sec.c_str() + 5);
                if (idx >= 0 && idx < 3) cur = &g_saved.bySlot[idx];
            }
            continue;
        }
        if (!cur) continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = TrimAscii(line.substr(0, eq));
        std::string val = TrimAscii(line.substr(eq + 1));

        if (key == "PlaneID") {
            cur->planeId = static_cast<int32_t>(std::strtol(val.c_str(), nullptr, 10));
            cur->valid   = (cur->planeId >= 0);
            if (cur->valid) g_saved.hasAnySaved = true;
        } else if (key == "SkinID") {
            cur->skinId = static_cast<int32_t>(std::strtol(val.c_str(), nullptr, 10));
        } else if (key == "Emblem0") {
            cur->emblems[0] = static_cast<int32_t>(std::strtol(val.c_str(), nullptr, 10));
        } else if (key == "Emblem1") {
            cur->emblems[1] = static_cast<int32_t>(std::strtol(val.c_str(), nullptr, 10));
        } else if (key == "Emblem2") {
            cur->emblems[2] = static_cast<int32_t>(std::strtol(val.c_str(), nullptr, 10));
        } else if (key == "Parts") {
            cur->parts = SplitIntVec(val);
        }
    }
    WriteLog(true, "Loaded wingman_save.ini (hasAnySaved=%d)", g_saved.hasAnySaved ? 1 : 0);
}

// -----------------------------------------------------------------------------
// PE Section & AOB Scanning Helpers
// -----------------------------------------------------------------------------
struct SectionRange {
    const uint8_t* start = nullptr;
    size_t         size  = 0;
};

bool GetSectionRange(uintptr_t moduleBase, const char* targetName, SectionRange& out) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(moduleBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(moduleBase + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        char name[9] = {};
        memcpy(name, sec[i].Name, 8);
        if (strcmp(name, targetName) == 0) {
            out.start = reinterpret_cast<const uint8_t*>(moduleBase + sec[i].VirtualAddress);
            out.size  = sec[i].Misc.VirtualSize;
            return true;
        }
    }
    return false;
}

// Pattern format: hex bytes separated by spaces, "??" for wildcard.
const uint8_t* FindUniquePattern(const SectionRange& sec, const char* patternStr, const char* label) {
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> mask;
    std::istringstream iss(patternStr);
    std::string tok;
    while (iss >> tok) {
        if (tok == "??" || tok == "?") {
            bytes.push_back(0);
            mask.push_back(0);
        } else {
            bytes.push_back(static_cast<uint8_t>(std::strtoul(tok.c_str(), nullptr, 16)));
            mask.push_back(1);
        }
    }
    if (bytes.empty() || sec.size < bytes.size()) return nullptr;

    const uint8_t* found = nullptr;
    size_t count = 0;
    const size_t limit = sec.size - bytes.size();
    for (size_t i = 0; i <= limit; ++i) {
        bool match = true;
        for (size_t j = 0; j < bytes.size(); ++j) {
            if (mask[j] && sec.start[i + j] != bytes[j]) {
                match = false;
                break;
            }
        }
        if (match) {
            found = sec.start + i;
            ++count;
            if (count > 1) break;
        }
    }

    if (count != 1) {
        WriteLog(false, "ERROR: AOB '%s' matched %zu times (expected 1)", label, count);
        return nullptr;
    }
    return found;
}

uintptr_t DecodeCallRel32(const uint8_t* fnBase, size_t callOffset, const char* label) {
    const uint8_t* site = fnBase + callOffset;
    if (site[0] != 0xE8) {
        WriteLog(false, "ERROR: Expected CALL (0xE8) at %s + 0x%zx, got 0x%02X", label, callOffset, site[0]);
        return 0;
    }
    int32_t rel = 0;
    memcpy(&rel, site + 1, sizeof(rel));
    return reinterpret_cast<uintptr_t>(site + 5 + rel);
}

void** FindVtableBySlot(const SectionRange& xcode, uintptr_t fnAddr, size_t slotOffset, size_t verifyOffset, uintptr_t verifyAddr, const char* label) {
    const size_t limit = xcode.size - sizeof(uintptr_t);
    for (size_t i = 0; i <= limit; i += sizeof(uintptr_t)) {
        uintptr_t val = *reinterpret_cast<const uintptr_t*>(xcode.start + i);
        if (val == fnAddr) {
            if (i < slotOffset) continue;
            const uint8_t* vtBase = xcode.start + i - slotOffset;
            if (verifyAddr != 0) {
                if ((i - slotOffset + verifyOffset + sizeof(uintptr_t)) > xcode.size) continue;
                uintptr_t v2 = *reinterpret_cast<const uintptr_t*>(vtBase + verifyOffset);
                if (v2 != verifyAddr) continue;
            }
            return const_cast<void**>(reinterpret_cast<const void* const*>(vtBase));
        }
    }
    WriteLog(false, "ERROR: Failed to find vtable for %s", label);
    return nullptr;
}

// -----------------------------------------------------------------------------
// Game Function Pointers & Hook State
// -----------------------------------------------------------------------------
using FnSquadOnOpen             = void(__fastcall*)(void* widget);
using FnSquadOnDecide           = uint8_t(__fastcall*)(void* widget);
using FnStandbyOnOpen           = void(__fastcall*)(void* widget);
using FnGetCommandDataList      = void(__fastcall*)(void* widget, TArray<uint8_t>* outCommands);
using FnCmdCtor                 = void(__fastcall*)(void* cmd);
using FnCmdCopy                 = void(__fastcall*)(void* dst, const void* src);
using FnCmdDtor                 = void(__fastcall*)(void* cmd);
using FnTArrayCmdResizeGrow     = void(__fastcall*)(TArray<uint8_t>* arr, int32_t prevNum);

using FnGetUILocalDataManager   = void*(__fastcall*)(void* widget);
using FnGetGameSaveData         = void*(__fastcall*)(void* gameInstance);
using FnPreDecideCleanup        = void(__fastcall*)(void* widget);
using FnPlayHangarSE            = void(__fastcall*)(void* world);
using FnGetCurrentLevelRow      = void*(__fastcall*)(void* widget);
using FnGetWingmanSettings      = void(__fastcall*)(void* levelRow, TArray<FLiveHangarWingmanSetting>* out);
using FnGetAutoSetupPlaneIDs    = void(__fastcall*)(void* widget, int32_t levelId, TArray<int32_t>* outPlaneIds);
using FnGetWingmanWeapons       = uint64_t(__fastcall*)(void* widget, int32_t planeId);
using FnFindPlaneCustomization  = void*(__fastcall*)(void* customMgr, int32_t planeId, uint8_t bFlag);
using FnFindPilotCustomization  = void*(__fastcall*)(void* planeCustom, uint8_t pilotSlot, uint8_t bFlag);
using FnSetPlaneID              = void(__fastcall*)(void* mapPtr, uint8_t planeIdx, int32_t planeId);
using FnSetWeapon               = void(__fastcall*)(void* mapPtr, uint8_t planeIdx, uint8_t spSlot, uint8_t weaponId);
using FnSetSkinID               = void(__fastcall*)(void* mapPtr, uint8_t planeIdx, int32_t skinId);
using FnSetEmblem               = void(__fastcall*)(void* mapPtr, uint8_t planeIdx, uint8_t emblemSlot, int32_t emblemId);
using FnGetPlaneID              = int32_t(__fastcall*)(void* mapPtr, uint8_t planeIdx);
using FnCommitWeapon            = void(__fastcall*)(void* uiLocalDataMgr, uint8_t planeIdx, uint8_t spSlot);
using FnGetSkinID               = int32_t(__fastcall*)(void* mapPtr, uint8_t planeIdx);
using FnGetEmblem               = int32_t(__fastcall*)(void* mapPtr, uint8_t planeIdx, uint8_t emblemSlot);
using FnGetParts                = const TArray<int32_t>*(__fastcall*)(void* mapPtr, uint8_t planeIdx);
using FnSetParts                = void(__fastcall*)(void* mapPtr, uint8_t planeIdx, const TArray<int32_t>* parts);
using FnGetHangarSlot           = int32_t(__fastcall*)(void* widget, uint8_t planeIdx);
using FnGetHangarView           = void*(__fastcall*)(void* world);
using FnFocusHangarSlot         = void(__fastcall*)(void* hangarView, int32_t slot);
using FnGetUserDataManager      = void*(__fastcall*)(void* widget);
using FnCustomDataCtor          = void(__fastcall*)(void* customData);
using FnCustomDataDtor          = void(__fastcall*)(void* customData);
using FnApplyPlaneToUserData    = void(__fastcall*)(void* widget, uint8_t planeIdx, int32_t planeId, void* outCustomData);
using FnUpdateHangar3DModel     = void(__fastcall*)(void* widget, int32_t planeId, void* customData);
using FnChangeHangarMenu        = void(__fastcall*)(void* widget, int32_t menuState);
using FnFMemoryFree             = void(__fastcall*)(void* ptr);
using FnGetTextManager          = void*(__fastcall*)();
using FnTextManagerLookup       = const FString*(__fastcall*)(void* textMgr, uint8_t flag, const FString* key, uint8_t* outFound);

struct GameApi {
    uintptr_t moduleBase = 0;

    void** squadVtable   = nullptr;
    void** standbyVtable = nullptr;

    FnGetCommandDataList     origGetCommandDataList = nullptr;
    FnSquadOnDecide          origSquadOnDecide        = nullptr;
    FnStandbyOnOpen          origStandbyOnOpen        = nullptr;

    FnCmdCtor                cmdCtor                  = nullptr;
    FnCmdCopy                cmdCopy                  = nullptr;
    FnCmdDtor                cmdDtor                  = nullptr;
    FnTArrayCmdResizeGrow    tarrayCmdResizeGrow      = nullptr;

    FnGetUILocalDataManager  getUILocalDataManager    = nullptr;
    FnGetGameSaveData        getGameSaveData          = nullptr;
    FnPreDecideCleanup       preDecideCleanup         = nullptr;
    FnPlayHangarSE           playHangarSE             = nullptr;
    FnGetCurrentLevelRow     getCurrentLevelRow       = nullptr;
    FnGetWingmanSettings     getWingmanSettings       = nullptr;
    FnGetAutoSetupPlaneIDs   getAutoSetupPlaneIDs     = nullptr;
    FnGetWingmanWeapons      getWingmanWeapons        = nullptr;
    FnFindPlaneCustomization findPlaneCustomization   = nullptr;
    FnFindPilotCustomization findPilotCustomization   = nullptr;
    FnSetPlaneID             setPlaneID               = nullptr;
    FnSetWeapon              setWeapon                = nullptr;
    FnSetSkinID              setSkinID                = nullptr;
    FnSetEmblem              setEmblem                = nullptr;
    FnGetPlaneID             getPlaneID               = nullptr;
    FnCommitWeapon           commitWeapon             = nullptr;
    FnGetSkinID              getSkinID                = nullptr;
    FnGetEmblem              getEmblem                = nullptr;
    FnGetParts               getParts                 = nullptr;
    FnSetParts               setParts                 = nullptr;
    FnGetHangarSlot          getHangarSlot            = nullptr;
    FnGetHangarView          getHangarView            = nullptr;
    FnFocusHangarSlot        focusHangarSlot          = nullptr;
    FnGetUserDataManager     getUserDataManager       = nullptr;
    FnCustomDataCtor         customDataCtor           = nullptr;
    FnCustomDataDtor         customDataDtor           = nullptr;
    FnApplyPlaneToUserData   applyPlaneToUserData     = nullptr;
    FnUpdateHangar3DModel    updateHangar3DModel      = nullptr;
    FnChangeHangarMenu       changeHangarMenu         = nullptr;
    FnFMemoryFree            fmemoryFree              = nullptr;
    FnGetTextManager         getTextManager           = nullptr;
    FnTextManagerLookup      textManagerLookup        = nullptr;

    void***                  gMallocPtr               = nullptr;
};

GameApi g_api;

// -----------------------------------------------------------------------------
// Unreal GMalloc FString Helpers
// -----------------------------------------------------------------------------
void* UnrealMalloc(size_t size) {
    if (!g_api.gMallocPtr || !*g_api.gMallocPtr) return nullptr;
    void* gmalloc = *g_api.gMallocPtr;
    void** vt = *reinterpret_cast<void***>(gmalloc);
    using FnGMallocAlloc = void*(__fastcall*)(void* self, size_t count, uint32_t alignment);
    auto fn = reinterpret_cast<FnGMallocAlloc>(vt[0x28 / sizeof(void*)]);
    return fn(gmalloc, size, 0);
}

void AssignUnrealFString(FString* dst, const std::wstring& src) {
    if (!dst) return;
    if (dst->Data) {
        g_api.fmemoryFree(dst->Data);
        dst->Data = nullptr;
        dst->Num  = 0;
        dst->Max  = 0;
    }
    if (src.empty()) return;
    size_t charCount = src.size() + 1;
    wchar_t* buf = static_cast<wchar_t*>(UnrealMalloc(charCount * sizeof(wchar_t)));
    if (!buf) return;
    memcpy(buf, src.c_str(), charCount * sizeof(wchar_t));
    dst->Data = buf;
    dst->Num  = static_cast<int32_t>(charCount);
    dst->Max  = static_cast<int32_t>(charCount);
}

bool FStringEquals(const FString* s, const wchar_t* target) {
    if (!s || !s->Data || s->Num <= 0) return false;
    return wcscmp(s->Data, target) == 0;
}

// -----------------------------------------------------------------------------
// Language Detection & Localized Labels
// -----------------------------------------------------------------------------
LangMode DetectGameLanguage() {
    if (g_config.language != LangMode::Auto) return g_config.language;
    if (!g_api.getTextManager || !g_api.textManagerLookup) return LangMode::En;

    void* mgr = g_api.getTextManager();
    if (!mgr) return LangMode::En;

    wchar_t keyBuf[] = L"HangarSquadronMenuTitle_Name_SquadronMenu";
    FString keyStr{};
    keyStr.Data = keyBuf;
    keyStr.Num  = static_cast<int32_t>(sizeof(keyBuf) / sizeof(wchar_t));
    keyStr.Max  = keyStr.Num;

    uint8_t found = 0;
    const FString* fs = g_api.textManagerLookup(mgr, 0, &keyStr, &found);
    if (!found || !fs || !fs->Data || fs->Num <= 1) return LangMode::En;

    // Inspect code points: Hiragana/Katakana => ja, Traditional markers => zh-TW, CJK => zh-CN
    bool hasCjk = false;
    for (int32_t i = 0; i < fs->Num - 1; ++i) {
        wchar_t ch = fs->Data[i];
        if ((ch >= 0x3040 && ch <= 0x30FF) || (ch >= 0x31F0 && ch <= 0x31FF)) {
            return LangMode::Ja;
        }
        if (ch >= 0x4E00 && ch <= 0x9FFF) {
            hasCjk = true;
            // Common Traditional Chinese characters in squadron/wingman titles ("隊", "編", "機", "選")
            if (ch == L'\u968A' || ch == L'\u7DE8' || ch == L'\u6A5F' || ch == L'\u9078') {
                return LangMode::ZhTW;
            }
        }
    }
    return hasCjk ? LangMode::ZhCN : LangMode::En;
}

void GetButtonStrings(bool hasSaved, std::wstring& outLabel, std::wstring& outDesc) {
    LangMode lang = DetectGameLanguage();
    switch (lang) {
    case LangMode::ZhCN:
        outLabel = L"使用上次僚机配置";
        outDesc  = hasSaved ? L"应用上一次手动选择的僚机编队配置。" : L"尚无已保存的配置，请先手动选择一次僚机。";
        break;
    case LangMode::ZhTW:
        outLabel = L"使用上次僚機配置";
        outDesc  = hasSaved ? L"套用上一次手動選擇的僚機編隊配置。" : L"尚無已儲存的配置，請先手動選擇一次僚機。";
        break;
    case LangMode::Ja:
        outLabel = L"前回の僚機編成を使用";
        outDesc  = hasSaved ? L"前回手動で選択した僚機編成を適用します。" : L"保存された編成がありません。先に手動選択してください。";
        break;
    case LangMode::En:
    default:
        outLabel = L"USE LAST WINGMAN SETUP";
        outDesc  = hasSaved ? L"Apply your previously manually selected wingman setup."
                            : L"No saved wingman setup yet. Select wingmen manually once to save.";
        break;
    }

    if (!g_config.customLabel.empty()) outLabel = g_config.customLabel;
    if (hasSaved && !g_config.customDesc.empty()) outDesc = g_config.customDesc;
    if (!hasSaved && !g_config.customEmptyDesc.empty()) outDesc = g_config.customEmptyDesc;
}

// -----------------------------------------------------------------------------
// World / UObject Helpers (matching Squad::OnDecide)
// -----------------------------------------------------------------------------
void* GetWorldFromWidget(void* widget) {
    if (!widget) return nullptr;
    using FnGetWorld = void*(__fastcall*)(void* obj);
    auto callGetWorld = [](void* obj) -> void* {
        void** vt = *reinterpret_cast<void***>(obj);
        return reinterpret_cast<FnGetWorld>(vt[0x188 / sizeof(void*)])(obj);
    };
    void* world = callGetWorld(widget);
    if (world) return world;

    void* parent = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(widget) + 0x20);
    for (int i = 0; i < 16 && parent; ++i) {
        world = callGetWorld(parent);
        if (world) return world;
        parent = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(parent) + 0x20);
    }
    return nullptr;
}

// -----------------------------------------------------------------------------
// Hook #3: Standby::OnOpen — capture confirmed manual wingman setup
// -----------------------------------------------------------------------------
void __fastcall Hook_StandbyOnOpen(void* widget) {
    WriteLog(true, "Standby::OnOpen enter");
    g_api.origStandbyOnOpen(widget);

    void* uiLocalDataMgr = g_api.getUILocalDataManager(widget);
    if (!uiLocalDataMgr) return;

    uint8_t isAutoSetup = *reinterpret_cast<uint8_t*>(reinterpret_cast<uint8_t*>(uiLocalDataMgr) + 0x349);
    if (isAutoSetup != 0) {
        WriteLog(true, "Standby::OnOpen skipped capture (bIsAutoSetup=%u)", isAutoSetup);
        return;
    }

    void* levelRow = g_api.getCurrentLevelRow(widget);
    if (!levelRow) return;

    TArray<FLiveHangarWingmanSetting> settings{};
    g_api.getWingmanSettings(levelRow, &settings);

    uint8_t* committedMap = reinterpret_cast<uint8_t*>(uiLocalDataMgr) + 0x1b0;
    int capturedCount = 0;

    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        int maxSlots = (settings.Num < 3) ? settings.Num : 3;
        for (int slot = 0; slot < maxSlots; ++slot) {
            const auto& st = settings.Data[slot];
            if (st.WingmanType == 0 || st.ForceSelectedPlaneID != -1) {
                continue;
            }
            uint8_t wingmanIdx = static_cast<uint8_t>(slot + 1);
            int32_t planeId = g_api.getPlaneID(committedMap, wingmanIdx);
            if (planeId < 0) continue;

            SavedWingmanSlot entry;
            entry.valid      = true;
            entry.planeId    = planeId;
            entry.skinId     = g_api.getSkinID(committedMap, wingmanIdx);
            entry.emblems[0] = g_api.getEmblem(committedMap, wingmanIdx, 0);
            entry.emblems[1] = g_api.getEmblem(committedMap, wingmanIdx, 1);
            entry.emblems[2] = g_api.getEmblem(committedMap, wingmanIdx, 2);

            const TArray<int32_t>* partsArr = g_api.getParts(committedMap, wingmanIdx);
            if (partsArr && reinterpret_cast<const void*>(partsArr) != committedMap &&
                partsArr->Data && partsArr->Num > 0 && partsArr->Num <= 16) {
                entry.parts.assign(partsArr->Data, partsArr->Data + partsArr->Num);
            }

            if (st.WingmanType >= 1 && st.WingmanType <= 4) {
                g_saved.byPilot[st.WingmanType] = entry;
            }
            g_saved.bySlot[slot] = entry;
            g_saved.hasAnySaved  = true;
            ++capturedCount;

            WriteLog(true, "Captured manual wingman slot=%d pilot=%u planeId=%d skinId=%d emblems=[%d,%d,%d] parts=%zu",
                slot, st.WingmanType, entry.planeId, entry.skinId,
                entry.emblems[0], entry.emblems[1], entry.emblems[2], entry.parts.size());
        }

        if (capturedCount > 0) {
            SaveStateToDiskLocked();
        }
    }

    if (settings.Data) {
        g_api.fmemoryFree(settings.Data);
    }
}

// -----------------------------------------------------------------------------
// Hook #1: Squad::GetCommandDataList — append custom command item
// -----------------------------------------------------------------------------
void __fastcall Hook_SquadGetCommandDataList(void* widget, TArray<uint8_t>* outCommands) {
    WriteLog(true, "Squad::GetCommandDataList enter");
    g_api.origGetCommandDataList(widget, outCommands);
    if (!outCommands) return;

    LoadConfigFile();

    bool hasSaved = false;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        hasSaved = g_saved.hasAnySaved;
    }

    if (!hasSaved && !g_config.showWhenEmpty) {
        return;
    }

    std::wstring label;
    std::wstring desc;
    GetButtonStrings(hasSaved, label, desc);

    alignas(16) uint8_t cmdBuf[0x200] = {};
    g_api.cmdCtor(cmdBuf);

    AssignUnrealFString(reinterpret_cast<FString*>(cmdBuf + 0x18), label);
    AssignUnrealFString(reinterpret_cast<FString*>(cmdBuf + 0x88), desc);
    AssignUnrealFString(reinterpret_cast<FString*>(cmdBuf + 0xf8), kCmdTag);

    if (!hasSaved) {
        cmdBuf[0x140] = 1; // bOverrideState
        cmdBuf[0x142] = 0; // Disabled
    }

    int32_t oldNum = outCommands->Num;
    int32_t newNum = oldNum + 1;
    outCommands->Num = newNum;
    if (newNum > outCommands->Max) {
        g_api.tarrayCmdResizeGrow(outCommands, oldNum);
    }
    uint8_t* dst = outCommands->Data + static_cast<size_t>(oldNum) * kCommandDataSize;
    g_api.cmdCopy(dst, cmdBuf);
    g_api.cmdDtor(cmdBuf);

    WriteLog(true, "Injected command item into Squad menu (hasSaved=%d, totalItems=%d)", hasSaved ? 1 : 0, newNum);
}

// -----------------------------------------------------------------------------
// Hook #2: Squad::OnDecide — handle "Use Last Wingman Setup"
// -----------------------------------------------------------------------------
uint8_t ApplySavedWingmanSetup(void* widget) {
    void* uiLocalDataMgr = g_api.getUILocalDataManager(widget);
    if (!uiLocalDataMgr) return 0;

    void* world = GetWorldFromWidget(widget);
    if (!world) return 0;

    void* gameInstance = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(world) + 0x1d8);
    if (!gameInstance) return 0;

    void* saveData = g_api.getGameSaveData(gameInstance);
    if (!saveData) return 0;

    void* customHolder = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(saveData) + 0xa8);
    void* customMgr    = customHolder ? (reinterpret_cast<uint8_t*>(customHolder) + 0x1e0) : nullptr;

    SavedWingmanState snapshot;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        snapshot = g_saved;
    }
    if (!snapshot.hasAnySaved) return 0;

    g_api.preDecideCleanup(widget);

    // Mark as AutoSetup-style transition so Standby's Cancel returns cleanly to Squad menu.
    *reinterpret_cast<uint8_t*>(reinterpret_cast<uint8_t*>(uiLocalDataMgr) + 0x349) = 1;

    g_api.playHangarSE(world);

    void* levelRow = g_api.getCurrentLevelRow(widget);
    if (!levelRow) return 0;
    int32_t levelId = *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(levelRow) + 0x08);

    TArray<FLiveHangarWingmanSetting> settings{};
    g_api.getWingmanSettings(levelRow, &settings);

    TArray<int32_t> autoPlanes{};
    g_api.getAutoSetupPlaneIDs(widget, levelId, &autoPlanes);

    uint8_t* pendingMap   = reinterpret_cast<uint8_t*>(uiLocalDataMgr) + 0x220;
    uint8_t* committedMap = reinterpret_cast<uint8_t*>(uiLocalDataMgr) + 0x1b0;
    void*    userDataMgr  = g_api.getUserDataManager(widget);
    void*    hangarView   = g_api.getHangarView(world);

    int32_t activeIdx = 0;
    int maxSlots = (settings.Num < 3) ? settings.Num : 3;

    for (int slot = 0; slot < maxSlots; ++slot) {
        const auto& st = settings.Data[slot];
        if (st.WingmanType == 0) continue;

        uint8_t wingmanIdx = static_cast<uint8_t>(slot + 1);
        int32_t fallbackPlaneId = (activeIdx < autoPlanes.Num && autoPlanes.Data) ? autoPlanes.Data[activeIdx] : -1;
        ++activeIdx;

        const SavedWingmanSlot* chosen = nullptr;
        if (st.ForceSelectedPlaneID == -1) {
            if (st.WingmanType >= 1 && st.WingmanType <= 4 && snapshot.byPilot[st.WingmanType].valid) {
                chosen = &snapshot.byPilot[st.WingmanType];
            } else if (snapshot.bySlot[slot].valid) {
                chosen = &snapshot.bySlot[slot];
            }
        }

        bool    usingSaved = false;
        int32_t planeId    = fallbackPlaneId;
        if (chosen && chosen->planeId >= 0) {
            // Verify the player still owns/has customization entry for this aircraft
            if (!customMgr || g_api.findPlaneCustomization(customMgr, chosen->planeId, 1) != nullptr) {
                planeId    = chosen->planeId;
                usingSaved = true;
            } else {
                WriteLog(true, "Saved planeId=%d for slot=%d not owned/found; falling back to auto planeId=%d",
                    chosen->planeId, slot, fallbackPlaneId);
            }
        }

        if (planeId < 0) {
            WriteLog(false, "WARN: No valid planeId for wingman slot=%d (fallback=%d)", slot, fallbackPlaneId);
            continue;
        }

        uint64_t weapons = g_api.getWingmanWeapons(widget, planeId);
        uint8_t  sp1     = static_cast<uint8_t>((weapons >> 32) & 0xFF);
        uint8_t  sp2     = static_cast<uint8_t>((weapons >> 40) & 0xFF);

        int32_t skinId     = 0;
        int32_t emblems[3] = { 0, 0, 0 };
        std::vector<int32_t> parts;

        if (usingSaved) {
            skinId     = (chosen->skinId != -1) ? chosen->skinId : 0;
            emblems[0] = chosen->emblems[0];
            emblems[1] = chosen->emblems[1];
            emblems[2] = chosen->emblems[2];
            parts      = chosen->parts;
        } else if (customMgr) {
            void* planeCustom = g_api.findPlaneCustomization(customMgr, planeId, 1);
            if (planeCustom) {
                uint8_t pilotSlot = 1;
                switch (st.WingmanType) {
                case 1: pilotSlot = 2; break;
                case 2: pilotSlot = 3; break;
                case 3: pilotSlot = 4; break;
                case 4: pilotSlot = 5; break;
                default: pilotSlot = 1; break;
                }
                void* pilotCustom = g_api.findPilotCustomization(planeCustom, pilotSlot, 1);
                if (pilotCustom) {
                    int32_t rawSkin = *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(pilotCustom) + 0x30);
                    skinId = (rawSkin != -1) ? rawSkin : 0;
                    const uint8_t* embBytes = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<uint8_t*>(pilotCustom) + 0x38);
                    if (embBytes) {
                        emblems[0] = embBytes[0];
                        emblems[1] = embBytes[1];
                        emblems[2] = embBytes[2];
                    }
                    const auto* srcParts = reinterpret_cast<const TArray<int32_t>*>(reinterpret_cast<uint8_t*>(pilotCustom) + 0x50);
                    if (srcParts && srcParts->Data && srcParts->Num > 0) {
                        parts.assign(srcParts->Data, srcParts->Data + srcParts->Num);
                    }
                }
            }
        }

        // 1. Write pending map (+0x220)
        g_api.setPlaneID(pendingMap, wingmanIdx, planeId);
        g_api.setWeapon(pendingMap, wingmanIdx, 0, sp1);
        g_api.setWeapon(pendingMap, wingmanIdx, 1, sp2);
        g_api.setSkinID(pendingMap, wingmanIdx, skinId);
        g_api.setEmblem(pendingMap, wingmanIdx, 0, emblems[0]);
        g_api.setEmblem(pendingMap, wingmanIdx, 1, emblems[1]);
        g_api.setEmblem(pendingMap, wingmanIdx, 2, emblems[2]);

        TArray<int32_t> partsView{};
        partsView.Data = parts.empty() ? nullptr : parts.data();
        partsView.Num  = static_cast<int32_t>(parts.size());
        partsView.Max  = partsView.Num;
        g_api.setParts(pendingMap, wingmanIdx, &partsView);

        // 2. Commit to committed map (+0x1b0)
        g_api.setPlaneID(committedMap, wingmanIdx, planeId);
        g_api.commitWeapon(uiLocalDataMgr, wingmanIdx, 0);
        g_api.commitWeapon(uiLocalDataMgr, wingmanIdx, 1);
        g_api.setSkinID(committedMap, wingmanIdx, g_api.getSkinID(pendingMap, wingmanIdx));
        g_api.setEmblem(committedMap, wingmanIdx, 0, g_api.getEmblem(pendingMap, wingmanIdx, 0));
        g_api.setEmblem(committedMap, wingmanIdx, 1, g_api.getEmblem(pendingMap, wingmanIdx, 1));
        g_api.setEmblem(committedMap, wingmanIdx, 2, g_api.getEmblem(pendingMap, wingmanIdx, 2));
        g_api.setParts(committedMap, wingmanIdx, g_api.getParts(pendingMap, wingmanIdx));

        // 3. Focus hangar slot, sync UserDataManager, and update 3D preview
        int32_t hangarSlot = g_api.getHangarSlot(widget, wingmanIdx);
        if (hangarView) {
            g_api.focusHangarSlot(hangarView, hangarSlot);
        }
        if (userDataMgr) {
            *reinterpret_cast<uint8_t*>(reinterpret_cast<uint8_t*>(userDataMgr) + 0xe0e) = wingmanIdx;
        }

        alignas(16) uint8_t customBuf[0x80] = {};
        g_api.customDataCtor(customBuf);
        g_api.applyPlaneToUserData(widget, wingmanIdx, planeId, customBuf);
        g_api.updateHangar3DModel(widget, planeId, customBuf);
        g_api.customDataDtor(customBuf);

        WriteLog(true, "Applied wingman slot=%d pilot=%u planeId=%d (saved=%d, skin=%d, sp=[%u,%u], parts=%zu)",
            slot, st.WingmanType, planeId, usingSaved ? 1 : 0, skinId, sp1, sp2, parts.size());
    }

    if (autoPlanes.Data) g_api.fmemoryFree(autoPlanes.Data);
    if (settings.Data)   g_api.fmemoryFree(settings.Data);

    // Transition straight to Standby (ELiveMenuHangarIDs::Standby == 0x0b? Wait: 0x0b in ChangeHangarMenu!).
    g_api.changeHangarMenu(widget, 0x0b);
    return 1;
}

uint8_t __fastcall Hook_SquadOnDecide(void* widget) {
    WriteLog(true, "Squad::OnDecide enter");
    using FnGetSelectedCmd = uint8_t*(__fastcall*)(void* widget);
    void** vt = *reinterpret_cast<void***>(widget);
    auto getSelected = reinterpret_cast<FnGetSelectedCmd>(vt[0x7a8 / sizeof(void*)]);
    uint8_t* item = getSelected(widget);

    if (item) {
        const auto* tag = reinterpret_cast<const FString*>(item + 0xf8);
        if (FStringEquals(tag, kCmdTag)) {
            WriteLog(true, "Squad::OnDecide triggered custom option '%ls'", kCmdTag);
            uint8_t res = ApplySavedWingmanSetup(widget);
            WriteLog(true, "Squad::OnDecide custom option exit=%u", res);
            return res;
        }
    }

    return g_api.origSquadOnDecide(widget);
}

// -----------------------------------------------------------------------------
// Hook Installation & Removal (pure vtable pointer swaps in .xcode)
// -----------------------------------------------------------------------------
bool PatchVtableSlot(void** vtable, size_t byteOffset, void* newFn, void** outOrig) {
    void** slot = reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(vtable) + byteOffset);
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
        WriteLog(false, "ERROR: VirtualProtect failed on vtable slot +0x%zx (err=%lu)", byteOffset, GetLastError());
        return false;
    }
    if (outOrig) *outOrig = *slot;
    *slot = newFn;
    VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
    return true;
}

bool ResolveAllSymbols() {
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!base) {
        WriteLog(false, "ERROR: GetModuleHandleW(nullptr) failed.");
        return false;
    }
    g_api.moduleBase = base;

    SectionRange srdata{}, xcode{};
    if (!GetSectionRange(base, ".srdata", srdata) || !GetSectionRange(base, ".xcode", xcode)) {
        WriteLog(false, "ERROR: Could not locate .srdata / .xcode PE sections.");
        return false;
    }

    // 1. Unique AOBs in .srdata
    const uint8_t* pSquadOnDecide = FindUniquePattern(srdata,
        "48 89 4C 24 08 55 53 56 57 41 55 41 56 41 57 48 8D 6C 24 D9 48 81 EC 00 01 00 00 48 8B 01 48 8B F1 FF 90 A8 07 00 00 4C 8B F8 48 85 C0 74 72",
        "Squad::OnDecide");
    const uint8_t* pStandbyOnOpen = FindUniquePattern(srdata,
        "48 89 5C 24 20 55 56 57 41 56 41 57 48 8B EC 48 83 EC 50 48 8B F9 E8 ?? ?? ?? ?? 48 8B CF E8 ?? ?? ?? ?? C6 80 0E 0E 00 00 04",
        "Standby::OnOpen");
    const uint8_t* pBaseGetCmdList = FindUniquePattern(srdata,
        "48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 30 83 7A 0C 00 48 8B FA 48 8B 1A 48 8B E9 8B 72 08 7C 1F",
        "Base::GetCommandDataList");
    const uint8_t* pCmdCtor = FindUniquePattern(srdata,
        "48 8D 05 ?? ?? ?? ?? 48 89 01 33 C0 48 89 41 08 88 41 10 48 89 41 18 48 89 41 20 48 89 41 28 48 89 41 30",
        "FLiveMenuCommandData::ctor");
    const uint8_t* pCustomDataDtor = FindUniquePattern(srdata,
        "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 48 8B 49 50 48 85 C9 74 05 E8 ?? ?? ?? ?? 48 8B 4B 38 48 85 C9 74 05",
        "FCustomData::dtor");
    const uint8_t* pResolveLocText = FindUniquePattern(srdata,
        "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 49 8B D8 0F B6 FA 48 8B F1 E8 ?? ?? ?? ?? 4C 8D 4C 24 58 4C 8B C3 40 0F B6 D7 48 8B C8 E8",
        "ResolveLocalizedText");

    if (!pSquadOnDecide || !pStandbyOnOpen || !pBaseGetCmdList || !pCmdCtor || !pCustomDataDtor || !pResolveLocText) {
        return false;
    }

    g_api.cmdCtor        = reinterpret_cast<FnCmdCtor>(const_cast<uint8_t*>(pCmdCtor));
    g_api.customDataDtor = reinterpret_cast<FnCustomDataDtor>(const_cast<uint8_t*>(pCustomDataDtor));

    // 2. Decode helper CALL targets inside ResolveLocalizedText, Base::GetCommandDataList, and Squad::OnDecide
    bool ok = true;
    auto req = [&](uintptr_t addr) -> uintptr_t {
        if (!addr) ok = false;
        return addr;
    };

    g_api.getTextManager    = reinterpret_cast<FnGetTextManager>(req(DecodeCallRel32(pResolveLocText, 0x18, "ResolveLocalizedText")));
    g_api.textManagerLookup = reinterpret_cast<FnTextManagerLookup>(req(DecodeCallRel32(pResolveLocText, 0x2c, "ResolveLocalizedText")));

    g_api.cmdDtor             = reinterpret_cast<FnCmdDtor>(req(DecodeCallRel32(pBaseGetCmdList, 0x02b, "GetCommandDataList")));
    g_api.tarrayCmdResizeGrow = reinterpret_cast<FnTArrayCmdResizeGrow>(req(DecodeCallRel32(pBaseGetCmdList, 0x1a7, "GetCommandDataList")));
    g_api.cmdCopy             = reinterpret_cast<FnCmdCopy>(req(DecodeCallRel32(pBaseGetCmdList, 0x1b9, "GetCommandDataList")));

    g_api.getUILocalDataManager  = reinterpret_cast<FnGetUILocalDataManager>(req(DecodeCallRel32(pSquadOnDecide, 0x032, "SquadOnDecide")));
    g_api.getGameSaveData        = reinterpret_cast<FnGetGameSaveData>(req(DecodeCallRel32(pSquadOnDecide, 0x0c3, "SquadOnDecide")));
    g_api.preDecideCleanup       = reinterpret_cast<FnPreDecideCleanup>(req(DecodeCallRel32(pSquadOnDecide, 0x0e0, "SquadOnDecide")));
    g_api.playHangarSE           = reinterpret_cast<FnPlayHangarSE>(req(DecodeCallRel32(pSquadOnDecide, 0x143, "SquadOnDecide")));
    g_api.getCurrentLevelRow     = reinterpret_cast<FnGetCurrentLevelRow>(req(DecodeCallRel32(pSquadOnDecide, 0x14b, "SquadOnDecide")));
    g_api.getWingmanSettings     = reinterpret_cast<FnGetWingmanSettings>(req(DecodeCallRel32(pSquadOnDecide, 0x15a, "SquadOnDecide")));
    g_api.getAutoSetupPlaneIDs   = reinterpret_cast<FnGetAutoSetupPlaneIDs>(req(DecodeCallRel32(pSquadOnDecide, 0x177, "SquadOnDecide")));
    g_api.getWingmanWeapons      = reinterpret_cast<FnGetWingmanWeapons>(req(DecodeCallRel32(pSquadOnDecide, 0x1c7, "SquadOnDecide")));
    g_api.findPlaneCustomization = reinterpret_cast<FnFindPlaneCustomization>(req(DecodeCallRel32(pSquadOnDecide, 0x3e7, "SquadOnDecide")));
    g_api.findPilotCustomization = reinterpret_cast<FnFindPilotCustomization>(req(DecodeCallRel32(pSquadOnDecide, 0x3ff, "SquadOnDecide")));
    g_api.setPlaneID             = reinterpret_cast<FnSetPlaneID>(req(DecodeCallRel32(pSquadOnDecide, 0x4a2, "SquadOnDecide")));
    g_api.setWeapon              = reinterpret_cast<FnSetWeapon>(req(DecodeCallRel32(pSquadOnDecide, 0x4b6, "SquadOnDecide")));
    g_api.setSkinID              = reinterpret_cast<FnSetSkinID>(req(DecodeCallRel32(pSquadOnDecide, 0x4e2, "SquadOnDecide")));
    g_api.setEmblem              = reinterpret_cast<FnSetEmblem>(req(DecodeCallRel32(pSquadOnDecide, 0x4f5, "SquadOnDecide")));
    g_api.getPlaneID             = reinterpret_cast<FnGetPlaneID>(req(DecodeCallRel32(pSquadOnDecide, 0x5fa, "SquadOnDecide")));
    g_api.commitWeapon           = reinterpret_cast<FnCommitWeapon>(req(DecodeCallRel32(pSquadOnDecide, 0x618, "SquadOnDecide")));
    g_api.getSkinID              = reinterpret_cast<FnGetSkinID>(req(DecodeCallRel32(pSquadOnDecide, 0x633, "SquadOnDecide")));
    g_api.getEmblem              = reinterpret_cast<FnGetEmblem>(req(DecodeCallRel32(pSquadOnDecide, 0x651, "SquadOnDecide")));
    g_api.getParts               = reinterpret_cast<FnGetParts>(req(DecodeCallRel32(pSquadOnDecide, 0x6b1, "SquadOnDecide")));
    g_api.setParts               = reinterpret_cast<FnSetParts>(req(DecodeCallRel32(pSquadOnDecide, 0x6c0, "SquadOnDecide")));
    g_api.getHangarSlot          = reinterpret_cast<FnGetHangarSlot>(req(DecodeCallRel32(pSquadOnDecide, 0x6d0, "SquadOnDecide")));
    g_api.getHangarView          = reinterpret_cast<FnGetHangarView>(req(DecodeCallRel32(pSquadOnDecide, 0x6e7, "SquadOnDecide")));
    g_api.focusHangarSlot        = reinterpret_cast<FnFocusHangarSlot>(req(DecodeCallRel32(pSquadOnDecide, 0x6f6, "SquadOnDecide")));
    g_api.getUserDataManager     = reinterpret_cast<FnGetUserDataManager>(req(DecodeCallRel32(pSquadOnDecide, 0x6fe, "SquadOnDecide")));
    g_api.customDataCtor         = reinterpret_cast<FnCustomDataCtor>(req(DecodeCallRel32(pSquadOnDecide, 0x71c, "SquadOnDecide")));
    g_api.applyPlaneToUserData   = reinterpret_cast<FnApplyPlaneToUserData>(req(DecodeCallRel32(pSquadOnDecide, 0x72f, "SquadOnDecide")));
    g_api.updateHangar3DModel    = reinterpret_cast<FnUpdateHangar3DModel>(req(DecodeCallRel32(pSquadOnDecide, 0x73d, "SquadOnDecide")));
    g_api.changeHangarMenu       = reinterpret_cast<FnChangeHangarMenu>(req(DecodeCallRel32(pSquadOnDecide, 0x85d, "SquadOnDecide")));
    g_api.fmemoryFree            = reinterpret_cast<FnFMemoryFree>(req(DecodeCallRel32(pSquadOnDecide, 0x86c, "SquadOnDecide")));

    if (!ok) return false;

    // 3. Decode GMalloc** from FMemory::Free + 0x0d (48 8B 0D disp32)
    const uint8_t* pFree = reinterpret_cast<const uint8_t*>(g_api.fmemoryFree);
    if (pFree[0x0d] != 0x48 || pFree[0x0e] != 0x8B || pFree[0x0f] != 0x0D) {
        WriteLog(false, "ERROR: Unexpected opcode at FMemory::Free + 0x0d (%02X %02X %02X)",
            pFree[0x0d], pFree[0x0e], pFree[0x0f]);
        return false;
    }
    int32_t gmDisp = 0;
    memcpy(&gmDisp, pFree + 0x10, sizeof(gmDisp));
    g_api.gMallocPtr = reinterpret_cast<void***>(const_cast<uint8_t*>(pFree + 0x14 + gmDisp));

    // 4. Locate SquadWidget & StandbyWidget vtables in .xcode
    uintptr_t squadDecideVa   = reinterpret_cast<uintptr_t>(pSquadOnDecide);
    uintptr_t baseGetCmdVa    = reinterpret_cast<uintptr_t>(pBaseGetCmdList);
    uintptr_t standbyOnOpenVa = reinterpret_cast<uintptr_t>(pStandbyOnOpen);

    g_api.squadVtable = FindVtableBySlot(xcode, squadDecideVa, 0x7e0, 0x820, baseGetCmdVa, "SquadWidget");
    g_api.standbyVtable = FindVtableBySlot(xcode, standbyOnOpenVa, 0x540, 0x540, standbyOnOpenVa, "StandbyWidget");
    if (!g_api.squadVtable || !g_api.standbyVtable) {
        return false;
    }

    WriteLog(true, "Resolved symbols: SquadVT=0x%llX (RVA 0x%llX), StandbyVT=0x%llX (RVA 0x%llX), GMalloc*=0x%llX (RVA 0x%llX)",
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_api.squadVtable)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_api.squadVtable) - base),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_api.standbyVtable)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_api.standbyVtable) - base),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_api.gMallocPtr)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_api.gMallocPtr) - base));

    return true;
}

void InitPaths() {
    wchar_t path[MAX_PATH] = {};
    if (g_hModule && GetModuleFileNameW(g_hModule, path, MAX_PATH) > 0) {
        std::wstring full(path);
        // Strip ...\dlls\main.dll -> mod root directory
        auto slash1 = full.find_last_of(L"\\/");
        if (slash1 != std::wstring::npos) {
            std::wstring parent = full.substr(0, slash1);
            auto slash2 = parent.find_last_of(L"\\/");
            if (slash2 != std::wstring::npos) {
                std::wstring leaf = parent.substr(slash2 + 1);
                if (_wcsicmp(leaf.c_str(), L"dlls") == 0) {
                    g_modDir = parent.substr(0, slash2);
                } else {
                    g_modDir = parent;
                }
            } else {
                g_modDir = parent;
            }
        }
    }
    if (g_modDir.empty()) g_modDir = L".";
    g_logPath    = g_modDir + L"\\AC8WingManSave.log";
    g_configPath = g_modDir + L"\\config.ini";
    g_savePath   = g_modDir + L"\\wingman_save.ini";
}

void Install() {
    InitPaths();
    LoadConfigFile();
    ResetLogFile();

    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        LoadStateFromDiskLocked();
    }

    if (!ResolveAllSymbols()) {
        WriteLog(false, "ERROR: Symbol resolution failed; hooks NOT installed.");
        return;
    }

    bool ok = true;
    ok = ok && PatchVtableSlot(g_api.squadVtable, 0x820, reinterpret_cast<void*>(&Hook_SquadGetCommandDataList),
        reinterpret_cast<void**>(&g_api.origGetCommandDataList));
    ok = ok && PatchVtableSlot(g_api.squadVtable, 0x7e0, reinterpret_cast<void*>(&Hook_SquadOnDecide),
        reinterpret_cast<void**>(&g_api.origSquadOnDecide));
    ok = ok && PatchVtableSlot(g_api.standbyVtable, 0x540, reinterpret_cast<void*>(&Hook_StandbyOnOpen),
        reinterpret_cast<void**>(&g_api.origStandbyOnOpen));

    g_hooksInstalled = ok;
    if (ok) {
        WriteLog(false, "All 3 vtable hooks installed successfully.");
    } else {
        WriteLog(false, "ERROR: Failed to install one or more vtable hooks.");
    }
}

void Uninstall() {
    if (!g_hooksInstalled) return;
    if (g_api.squadVtable && g_api.origGetCommandDataList) {
        PatchVtableSlot(g_api.squadVtable, 0x820, reinterpret_cast<void*>(g_api.origGetCommandDataList), nullptr);
    }
    if (g_api.squadVtable && g_api.origSquadOnDecide) {
        PatchVtableSlot(g_api.squadVtable, 0x7e0, reinterpret_cast<void*>(g_api.origSquadOnDecide), nullptr);
    }
    if (g_api.standbyVtable && g_api.origStandbyOnOpen) {
        PatchVtableSlot(g_api.standbyVtable, 0x540, reinterpret_cast<void*>(g_api.origStandbyOnOpen), nullptr);
    }
    g_hooksInstalled = false;
    WriteLog(false, "Vtable hooks uninstalled cleanly.");
}

void* __fastcall Mod_DeletingDtor(void* self, uint32_t flags) {
    if (InterlockedDecrement(&g_instances) == 0) {
        Uninstall();
    }
    // Base destructor destroys ModName/ModVersion/ModDescription/ModAuthors constructed by CppUserModBase().
    reinterpret_cast<RC::CppUserModBase*>(self)->RC::CppUserModBase::~CppUserModBase();
    if (flags & 1) {
        std::free(self);
    }
    return self;
}

void* __fastcall Mod_NoOp() {
    return nullptr;
}

} // namespace

extern "C" __declspec(dllexport) void* start_mod() {
    auto* mod = static_cast<ModObjectLayout*>(std::calloc(1, sizeof(ModObjectLayout)));
    if (!mod) return nullptr;

    new (static_cast<void*>(mod)) RC::CppUserModBase();

    g_modVtable[0] = nullptr; // RTTI slot
    g_modVtable[1] = reinterpret_cast<void*>(&Mod_DeletingDtor);
    for (size_t i = 2; i <= kVtableSlots; ++i) {
        g_modVtable[i] = reinterpret_cast<void*>(&Mod_NoOp);
    }
    mod->vtable = &g_modVtable[1];

    mod->ModName        = kModName;
    mod->ModVersion     = kModVersion;
    mod->ModDescription = kModDesc;
    mod->ModAuthors     = kModAuthor;

    if (InterlockedIncrement(&g_instances) == 1) {
        Install();
    }
    return mod;
}

extern "C" __declspec(dllexport) void uninstall_mod(void* mod) {
    if (!mod) return;
    using FnDeletingDtor = void*(__fastcall*)(void* self, uint32_t flags);
    void** vt = *reinterpret_cast<void***>(mod);
    reinterpret_cast<FnDeletingDtor>(vt[0])(mod, 1);
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
