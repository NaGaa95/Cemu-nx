#include "SwitchAddressSpace.h"
#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_image.h>

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <map>
#include <unordered_map>
#include <iterator>
#include <initializer_list>
#include <array>
#include <climits>
#include <string>
#include <vector>
#include <deque>
#include <algorithm>
#include <functional>
#include <atomic>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <memory>
#include <unordered_set>
#include <utility>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <dirent.h>

#include "griddb.h"
#include "cemu_container_title.h"
#include "cemu_titles.h"
#include "cemu_settings.h"
#include "gfxpacks.h"
#include "shader_packs.h"
#include "install.h"
#include "forwarder.h"
#include "launcher_update.h"
#include "localization.h"
#include "SwitchStorage.h"
#include "ui_audio.h"
#include "ui_kit.h"
#if defined(__SWITCH2__)
#include "nx2_platform.h"
#endif

static const char *tr(const char *text) {
  return LauncherLocalization::Translate(text ? text : "").data();
}
static std::string uiText(const char *text) {
  return std::string(LauncherLocalization::Translate(text ? text : ""));
}

static void drawToastOverlay();
static void pumpCoverDecodeResults();
static void cancelQueuedCoverDecodes();
static void stopCoverDecodeWorker();
#if defined(__SWITCH2__)
static void drawJoyConMouseCursor();
static void presentUi(SDL_Renderer *renderer) { drawToastOverlay(); drawJoyConMouseCursor(); SDL_RenderPresent(renderer); }
#else
static void presentUi(SDL_Renderer *renderer) { drawToastOverlay(); SDL_RenderPresent(renderer); }
#endif
#define SDL_RenderPresent presentUi

// SDL uses Xbox button names.
#define BTN_CONFIRM  SDL_CONTROLLER_BUTTON_B
#define BTN_CANCEL   SDL_CONTROLLER_BUTTON_A
#define BTN_X        SDL_CONTROLLER_BUTTON_Y
#define BTN_Y        SDL_CONTROLLER_BUTTON_X

static const char *DATA_DIR    = "sdmc:/switch/cemu";
static const char *EMU_HOST_DIR= "sdmc:/switch/cemu/.emu";
static const char *LAUNCHER_INI= "sdmc:/switch/cemu/launcher.ini";
static const char *COVERS_DIR  = "sdmc:/switch/cemu/covers";
static const char *GAMECFG_DIR = "sdmc:/switch/cemu/gamecfg";
static const char *DEF_GAMEDIR = "sdmc:/switch/cemu/games";
static const char *SETTINGS_XML= "sdmc:/switch/cemu/settings.xml";
static const char *GAMEPROFILES_DIR = "sdmc:/switch/cemu/gameProfiles";
static const char *GRAPHICPACKS_DIR = "sdmc:/switch/cemu/graphicPacks";
static const char *LSFG_DIR = "sdmc:/switch/cemu/lsfg";
static const char *LSFG_DLL_FILE = "sdmc:/switch/cemu/lsfg/Lossless.dll";
// The folder homebrew with frame generation share: looked in first
static const char *LSFG_SHARED_DLL_FILE = "sdmc:/config/lsfg/Lossless.dll";
#if defined(__SWITCH2__)
// The Switch 2 launcher and its cores live beside the Switch's, so one SD card serves both consoles.
static const char *LAUNCHER_NRO = "sdmc:/switch/cemu/cemu-nx2.nro";
static std::string g_launcherNroPath = LAUNCHER_NRO;
static const char *EMU_NRO_SRC = "romfs:/emu/cemu_core.nro";
static const char *EMU_HASH_SRC = "romfs:/emu/cemu_core.sha256";
static const char *EMU_NRO_DST = "sdmc:/switch/cemu/.emu/cemu_core_nx2.nro";
#else
static const char *LAUNCHER_NRO = "sdmc:/switch/cemu/cemu.nro";
static std::string g_launcherNroPath = LAUNCHER_NRO;
static const char *EMU_NRO_SRC = "romfs:/emu/cemu_core.nro";
static const char *EMU_HASH_SRC = "romfs:/emu/cemu_core.sha256";
static const char *EMU_NRO_DST = "sdmc:/switch/cemu/.emu/cemu_core.nro";
#endif
static const char *LAUNCH_HANDOFF = "sdmc:/switch/cemu/switch.ini";
// The release each build last installed: the two consoles' builds can share one SD card.
#if defined(__SWITCH2__)
static const char *INSTALLED_RELEASE_TAG_KEY = "Wrapper/InstalledReleaseTagNX2";
#else
static const char *INSTALLED_RELEASE_TAG_KEY = "Wrapper/InstalledReleaseTag";
#endif

struct KV { std::string k, v; };
struct Store {
  std::vector<KV> kv;
  mutable std::unordered_map<std::string,size_t> index;
  mutable size_t indexedSize=SIZE_MAX;
};

static Store g_global;
static Store g_game;
static Store g_titles;
static Store g_containerTitles;
static Store g_gameIdentities;
static Store *g_active = &g_global;
static int g_systemCemuLanguage = 1;
static const char *g_systemLanguageName = "English";
static const char *TITLES_INI = "sdmc:/switch/cemu/titles.ini";
static const char *CONTAINER_TITLES_INI = "sdmc:/switch/cemu/container_titles.ini";
static const char *GAME_IDENTITIES_INI = "sdmc:/switch/cemu/game_identities.ini";

static std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}

static void setLauncherPathFromArg(const char *path) {
  if(!path||!path[0]) return;
  std::string candidate=path;
  std::replace(candidate.begin(),candidate.end(),'\\','/');
  if(candidate.rfind("sdmc:/",0)!=0||candidate.find("/../")!=std::string::npos||
     candidate.find("/./")!=std::string::npos) return;
  std::string lowercase=candidate;
  std::transform(lowercase.begin(),lowercase.end(),lowercase.begin(),
    [](unsigned char value){ return (char)std::tolower(value); });
  if(lowercase.size()<4||lowercase.compare(lowercase.size()-4,4,".nro")!=0) return;
  g_launcherNroPath=std::move(candidate);
}
static void ensureStoreIndex(const Store &s) {
  if(s.indexedSize==s.kv.size())return;
  s.index.clear();s.index.reserve(s.kv.size());
  for(size_t item=0;item<s.kv.size();item++)s.index[s.kv[item].k]=item;
  s.indexedSize=s.kv.size();
}
static void invalidateStoreIndex(Store &s) {
  s.index.clear();s.indexedSize=SIZE_MAX;
}
static const char *storeGet(Store &s, const char *key, const char *def) {
  ensureStoreIndex(s);
  const auto found=s.index.find(key);
  return found==s.index.end()?def:s.kv[found->second].v.c_str();
}
static void storeSet(Store &s, const char *key, const char *val) {
  ensureStoreIndex(s);
  const auto found=s.index.find(key);
  if(found!=s.index.end()){s.kv[found->second].v=val;return;}
  s.kv.push_back({key,val});s.index[s.kv.back().k]=s.kv.size()-1;s.indexedSize=s.kv.size();
}
static void storeRemove(Store &s, const char *key) {
  ensureStoreIndex(s);const auto found=s.index.find(key);if(found==s.index.end())return;
  s.kv.erase(s.kv.begin()+found->second);invalidateStoreIndex(s);
}
static void storeRemovePrefix(Store &s, const char *prefix) {
  const size_t length = strlen(prefix);
  s.kv.erase(std::remove_if(s.kv.begin(), s.kv.end(), [&](const KV &entry) {
    return entry.k.compare(0, length, prefix) == 0;
  }), s.kv.end());
  invalidateStoreIndex(s);
}
static bool recoverAtomicFile(const std::string &path);
static void storeLoad(Store &s, const char *path) {
  s.kv.clear();
  invalidateStoreIndex(s);
  if (!recoverAtomicFile(path)) return;
  FILE *f = fopen(path, "r");
  if (!f) return;
  // Persistent library identities include canonical/current paths and a short
  // rename history.  Keep a comfortably bounded line buffer so a valid Switch
  // path is never truncated while loading that registry.
  char line[32768];
  while (fgets(line, sizeof(line), f)) {
    std::string t = trim(line);
    if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') continue;
    size_t eq = t.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trim(t.substr(0, eq)), v = trim(t.substr(eq + 1));
    if (!k.empty()) s.kv.push_back({ k, v });
  }
  fclose(f);
}

static bool queryRegularFile(const std::string &path, bool &exists) {
  struct stat st{};
  if (stat(path.c_str(), &st) == 0) {
    exists = true;
    return S_ISREG(st.st_mode);
  }
  exists = false;
  return errno == ENOENT;
}

static int allowedCpuCores() {
  u64 mask = 0;
  if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)))
    return 3;
  int cores = 0;
  for (int core = 0; core < 4; core++)
    if (mask & (UINT64_C(1) << core)) cores++;
  return cores ? cores : 3;
}

static bool regularFileExists(const std::string &path) {
  bool exists = false;
  return queryRegularFile(path, exists) && exists;
}

static bool lsfgDllInstalled() {
  return regularFileExists(LSFG_SHARED_DLL_FILE) || regularFileExists(LSFG_DLL_FILE);
}

// A Lossless.dll in Cemu's own folder moves to the shared one, unless one is there already
static void shareLsfgDll() {
  if (regularFileExists(LSFG_SHARED_DLL_FILE) || !regularFileExists(LSFG_DLL_FILE)) return;
  mkdir("sdmc:/config", 0777);
  mkdir("sdmc:/config/lsfg", 0777);
  if (rename(LSFG_DLL_FILE, LSFG_SHARED_DLL_FILE) == 0) rmdir(LSFG_DIR);
}

static bool recoverAtomicFile(const std::string &path) {
  const std::string tmp = path + ".tmp";
  const std::string old = path + ".old";
  bool currentExists = false, oldExists = false, tmpExists = false;
  if (!queryRegularFile(path, currentExists) || !queryRegularFile(old, oldExists) ||
      !queryRegularFile(tmp, tmpExists)) return false;
  if (!currentExists && oldExists) {
    if (rename(old.c_str(), path.c_str()) != 0) return false;
    fsdevCommitDevice("sdmc");
    currentExists = true;
    oldExists = false;
  }
  if (tmpExists && remove(tmp.c_str()) != 0) return false;
  if (currentExists && oldExists && remove(old.c_str()) != 0) return false;
  if (tmpExists || oldExists) fsdevCommitDevice("sdmc");
  return true;
}

static bool replaceAtomic(const std::string &path, const std::string &tmp) {
  const std::string old = path + ".old";
  bool hadCurrent = false, oldExists = false, tmpExists = false;
  if (!queryRegularFile(path, hadCurrent) || !queryRegularFile(old, oldExists) ||
      !queryRegularFile(tmp, tmpExists) || !tmpExists) return false;
  if (oldExists && remove(old.c_str()) != 0) return false;
  if (hadCurrent && rename(path.c_str(), old.c_str()) != 0) return false;
  if (rename(tmp.c_str(), path.c_str()) != 0) {
    if (hadCurrent) {
      rename(old.c_str(), path.c_str());
      fsdevCommitDevice("sdmc");
    }
    return false;
  }
  fsdevCommitDevice("sdmc");
  if (hadCurrent && remove(old.c_str()) == 0) fsdevCommitDevice("sdmc");
  return true;
}

static bool writeAtomicText(const std::string &path, const std::string &text) {
  const std::string tmp = path + ".tmp";
  if (!recoverAtomicFile(path)) return false;

  FILE *file = fopen(tmp.c_str(), "wb");
  if (!file) return false;
  bool ok = fwrite(text.data(), 1, text.size(), file) == text.size();
  if (fflush(file) != 0 || fsync(fileno(file)) != 0) ok = false;
  if (fclose(file) != 0) ok = false;
  if (!ok) { remove(tmp.c_str()); return false; }
  if (!replaceAtomic(path, tmp)) { remove(tmp.c_str()); return false; }
  return true;
}

static bool storeSave(Store &s, const char *path) {
  mkdir(DATA_DIR, 0777);
  std::string text = "# Cemu launcher\n";
  for (auto &e : s.kv) text += e.k + " = " + e.v + "\n";
  return writeAtomicText(path, text);
}

static const char *iniGet(const char *key, const char *def) {
  if (g_active == &g_game) {
    for (auto &e : g_game.kv)   if (e.k == key) return e.v.c_str();
    for (auto &e : g_global.kv) if (e.k == key) return e.v.c_str();
    return def;
  }
  return storeGet(*g_active, key, def);
}
static void iniSet(const char *key, const char *val) { storeSet(*g_active, key, val); }

enum OType { OT_CHOICE, OT_RANGE, OT_ACTION, OT_STATUS };
struct Choice { const char *label, *val; };
struct Opt {
  const char *label;
  const char *key;
  OType type;
  const Choice *ch; int nch;
  int lo, hi, step;
  const char *def;
};
#define O_CHOICE(l,k,c,d)      { l, k, OT_CHOICE, c, (int)(sizeof(c)/sizeof(*c)), 0,0,0, d }
#define O_RANGE(l,k,lo,hi,s,d) { l, k, OT_RANGE,  nullptr,0, lo,hi,s, d }
#define O_ACTION(l)            { l, nullptr, OT_ACTION, nullptr,0, 0,0,0, nullptr }
#define O_STATUS(l)            { l, nullptr, OT_STATUS, nullptr,0, 0,0,0, nullptr }
#define O_STATUS_KEY(l,k)      { l, k, OT_STATUS, nullptr,0, 0,0,0, nullptr }

static const Choice C_cpumode[]  = { {"Multi-core recompiler","3"}, {"Single-core recompiler","1"},
                                     {"Interpreter (slow)","0"} };
// ActiveSettings stores the CPU timer as a shift value.
static const Choice C_timer[]    = { {"1x (normal)","3"}, {"2x faster","2"}, {"4x faster","1"}, {"8x faster","0"},
                                     {"0.5x slower","4"}, {"0.25x slower","5"} };
static const Choice C_bool[]     = { {"Off","false"}, {"On","true"} };
static const Choice C_bool01[]   = { {"Off","0"}, {"On","1"} };
static const Choice C_audioBackend[] = { {"audren","audren"}, {"audout","audout"} };
#if defined(__SWITCH2__)
static const Choice C_backend[]  = { {"Drako3D","deko3d"}, {"Vulkan (NVK)","vk"}, {"OpenGL (NVC0)","gl"},
                                     {"OpenGL (Zink/NVK)","zink"} };
#else
static const Choice C_backend[]  = { {"Deko3D","deko3d"}, {"Vulkan (NVK)","vk"}, {"OpenGL (NVC0)","gl"},
                                     {"OpenGL (Zink/NVK)","zink"} };
#endif
static const Choice C_barriers[] = { {"Disabled","false"}, {"Enabled","true"} };
static const Choice C_filter[]   = { {"Bilinear","0"}, {"Bicubic","1"}, {"Hermite","2"}, {"Nearest","3"} };
static const Choice C_scaling[]  = { {"Keep aspect ratio","0"}, {"Stretch","1"} };
static const Choice C_ovpos[]    = { {"Disabled","0"}, {"Top-left","1"}, {"Top-center","2"}, {"Top-right","3"},
                                     {"Bottom-left","4"}, {"Bottom-center","5"}, {"Bottom-right","6"} };
static const Choice C_lang[]     = { {"Auto","-1"}, {"Japanese","0"}, {"English","1"}, {"French","2"}, {"German","3"},
                                     {"Italian","4"}, {"Spanish","5"}, {"Chinese","6"}, {"Korean","7"},
                                     {"Dutch","8"}, {"Portuguese","9"}, {"Russian","10"}, {"Taiwanese","11"} };
static const Choice C_ctype[]    = { {"Wii U GamePad","GamePad"}, {"Pro Controller","Pro"}, {"Classic Controller","Classic"},
                                     {"Wii Remote + MotionPlus","Wiimote"}, {"Wii Remote + MotionPlus + Nunchuk","WiimoteNunchuk"} };
static const Choice C_secondaryCtype[] = { {"Pro Controller","Pro"}, {"Classic Controller","Classic"},
                                           {"Wii Remote + MotionPlus","Wiimote"}, {"Wii Remote + MotionPlus + Nunchuk","WiimoteNunchuk"} };
static const Choice C_gamepadLayout[] = { {"TV only","off"}, {"PAD only","pad"}, {"PAD on right","right"}, {"PAD on left","left"},
                                           {"PAD below TV","below"}, {"PAD above TV","above"} };
#if defined(__SWITCH2__)
static const Choice C_gameShareScreen[] = { {"GamePad","false"}, {"TV","true"} };
#endif
static const Choice C_lsfgMode[] = { {"Adaptive","adaptive"}, {"Fixed","fixed"} };
static const Choice C_lsfgMult[] = { {"2x","2"}, {"3x","3"}, {"4x","4"} };
static const Choice C_lsfgTarget[] = {
#if defined(__SWITCH2__)
  {"Auto (Display)","0"}, {"50 FPS (PAL)","50"}, {"60 FPS","60"}, {"90 FPS","90"}, {"120 FPS","120"}
#else
  {"Auto (60 Hz)","0"}, {"50 FPS (PAL)","50"}, {"60 FPS","60"}
#endif
};
static const Choice C_lsfgFlowScale[] = { {"Quarter resolution","0.25"}, {"Half resolution","0.5"},
                                           {"Full resolution","1"} };
#if defined(__SWITCH2__)
#define LSFG_DEFAULT_FLOW_SCALE "0.5"
#else
#define LSFG_DEFAULT_FLOW_SCALE "0.25"
#endif
static const Choice C_players[]  = { {"1","1"}, {"2","2"}, {"3","3"}, {"4","4"},
                                     {"5","5"}, {"6","6"}, {"7","7"}, {"8","8"} };
struct InputMapping { const char *label, *emu, *key, *def; };
static const InputMapping C_inputMappings[] = {
  {"A", "A", "in_A", "A"}, {"B", "B", "in_B", "B"},
  {"X", "X", "in_X", "X"}, {"Y", "Y", "in_Y", "Y"},
  {"L", "L", "in_L", "L"}, {"R", "R", "in_R", "R"},
  {"ZL", "ZL", "in_ZL", "ZL"}, {"ZR", "ZR", "in_ZR", "ZR"},
  {"Plus", "Plus", "in_Plus", "PLUS"}, {"Minus", "Minus", "in_Minus", "MINUS"},
  {"D-Pad Up", "Up", "in_Up", "DUP"}, {"D-Pad Down", "Down", "in_Down", "DDOWN"},
  {"D-Pad Left", "Left", "in_Left", "DLEFT"}, {"D-Pad Right", "Right", "in_Right", "DRIGHT"},
  {"L-Stick click", "StickL", "in_StickL", "LCLICK"},
  {"R-Stick click", "StickR", "in_StickR", "RCLICK"},
  {"Pointer recenter", "Recenter", "in_Recenter", "RCLICK"},
};
static const Choice C_launcherTheme[] = { {"Wii U","wiiu"}, {"Classic","classic"} };
static const Choice C_gridColumns[] = { {"3","3"}, {"4","4"}, {"5","5"}, {"6","6"}, {"7","7"}, {"8","8"} };
static const Choice C_gridRows[] = { {"1","1"}, {"2","2"}, {"3","3"} };
static const Choice C_startPage[] = { {"Recent","recent"}, {"All games","all"}, {"Favorites","favorites"} };
static const Choice C_uiLanguage[] = { {"System","system"}, {"English","en"}, {"Français","fr"},
                                       {"Deutsch","de"}, {"Español","es"}, {"Italiano","it"},
                                       {"Português","pt"}, {"简体中文","zh-CN"},
                                       {"繁體中文","zh-TW"} };

enum { SCR_CPU, SCR_GRAPHICS, SCR_FRAMEGEN, SCR_AUDIO, SCR_OVERLAY, SCR_INPUT, SCR_COUNT };

#ifdef __SWITCH2__
static constexpr char CPU_BOOST_KEY[]="Wrapper/KeepCpuBoost";
#endif

static const Opt S_cpu[] = {
#ifdef __SWITCH2__
  O_CHOICE("CPU Boost", CPU_BOOST_KEY, C_bool, "false"),
#endif
  O_CHOICE("CPU mode",         "cpuMode",       C_cpumode, "3"),
  O_CHOICE("CPU timer speed",  "TimerShiftFactor", C_timer, "3"),
  O_CHOICE("Hardware video decoding",  "H264HardwareDecode", C_bool,    "true"),
  O_STATUS_KEY("CPU cores",    "cpu-cores"),
};
static const Opt S_graphics[] = {
  O_CHOICE("Renderer",              "Wrapper/Renderer", C_backend, LAUNCHER_DEFAULT_RENDERER),
  O_CHOICE("VSync",                 "VSync",             C_bool01,  "0"),
  O_CHOICE("Triple buffering",      "TripleBuffer",      C_bool01,  "1"),
  O_CHOICE("Async shader compile",  "AsyncCompile",      C_bool,    "true"),
  O_CHOICE("Accurate barriers (Vulkan)", "vkAccurateBarriers", C_barriers, "true"),
  O_CHOICE("Upscale filter",        "UpscaleFilter",     C_filter,  "1"),
  O_CHOICE("Downscale filter",      "DownscaleFilter",   C_filter,  "0"),
  O_CHOICE("Fullscreen scaling",    "FullscreenScaling", C_scaling, "0"),
  O_CHOICE("GamePad screen",        "GamePadLayout",     C_gamepadLayout, "off"),
#if defined(__SWITCH2__)
  O_CHOICE("GameShare screen",      "Wrapper/GameShareSwap", C_gameShareScreen, "false"),
#endif
};
static const Opt S_audio[] = {
  O_CHOICE("Audio backend",    "Wrapper/AudioBackend", C_audioBackend, "audren"),
  O_RANGE ("TV volume",        "TVVolume",    0, 100, 5, "50"),
  O_CHOICE("GamePad audio",    "PadAudio",    C_bool,    "true"),
  O_RANGE ("GamePad volume",   "PadVolume",   0, 100, 5, "50"),
  O_RANGE ("Audio latency",    "AudioDelay",  0, 23,  1, "2"),
};
static const Opt S_framegen[] = {
  O_CHOICE("LSFG", "Wrapper/LSFGEnabled", C_bool, "false"),
  O_STATUS("Lossless.dll"),
  O_CHOICE("Mode", "Wrapper/LSFGMode", C_lsfgMode, "adaptive"),
  O_CHOICE("Multiplier", "Wrapper/LSFGMultiplier", C_lsfgMult, "2"),
  O_CHOICE("Adaptive target", "Wrapper/LSFGTargetFps", C_lsfgTarget, "0"),
  O_CHOICE("Flow resolution", "Wrapper/LSFGFlowScale", C_lsfgFlowScale, LSFG_DEFAULT_FLOW_SCALE),
  O_CHOICE("Performance mode", "Wrapper/LSFGPerformance", C_bool, "true"),
#if defined(__SWITCH2__)
  O_CHOICE("Half precision (FP16)", "Wrapper/LSFGFp16", C_bool, "false"),
  O_CHOICE("120 Hz Docked Mode", "Wrapper/LSFG120Hz", C_bool, "false"),
#endif
  O_CHOICE("MAKO Scaler", "Wrapper/MakoScaler", C_bool, "false"),
  O_RANGE ("MAKO Scaler sharpness", "Wrapper/MakoScalerSharpness", 0, 100, 5, "50"),
  O_CHOICE("MAKO SMAA", "Wrapper/MakoSMAA", C_bool, "false"),
};
static const Opt S_overlay[] = {
  O_CHOICE("FPS counter",      "OverlayFPS",         C_bool,  "false"),
  O_CHOICE("Overlay position", "OverlayPosition",    C_ovpos, "1"),
  O_CHOICE("Shader-compile notice","NotifShaderCompile",C_bool,"true"),
};
static const Opt O_console_language = O_CHOICE("Console language", "console_language", C_lang, "-1");
static const Opt S_input[] = {
  O_CHOICE("Controller type",  "in_type",   C_ctype, "GamePad"),
  O_CHOICE("Additional controllers", "in_secondary_type", C_secondaryCtype, "Pro"),
  O_CHOICE("Active players",   "in_players", C_players, "1"),
  O_CHOICE("Rumble",           "in_rumble", C_bool,  "true"),
  O_RANGE ("Stick dead zone",  "in_deadzone", 0, 50, 1, "15"),
#if defined(__SWITCH2__)
  O_CHOICE("Joy-Con mouse",    "in_joycon_mouse", C_bool, "true"),
#endif
  O_ACTION("Control mapping"),
  O_CHOICE("Skylanders Portal",      "UsbSkylanders", C_bool, "false"),
  O_CHOICE("Disney Infinity Base",   "UsbInfinity",   C_bool, "false"),
  O_CHOICE("LEGO Dimensions Toypad", "UsbDimensions", C_bool, "false"),
};
static const Opt S_launcher[] = {
  O_CHOICE("Language",          "Wrapper/Language",       C_uiLanguage,    "system"),
  O_CHOICE("Theme",             "Wrapper/Theme",          C_launcherTheme, "wiiu"),
  O_CHOICE("Start page",        "Wrapper/StartPage",      C_startPage,     "recent"),
  O_CHOICE("Games per row",     "Wrapper/GridColumns",    C_gridColumns,   "5"),
  O_CHOICE("Rows per page",     "Wrapper/GridRows",       C_gridRows,      "2"),
  O_CHOICE("Show game titles",  "Wrapper/ShowGameTitles", C_bool,          "true"),
  O_CHOICE("Show region flags", "Wrapper/ShowRegionFlags", C_bool,         "true"),
  O_CHOICE("Show custom settings badges", "Wrapper/ShowCustomSettingsBadges", C_bool, "true"),
  O_CHOICE("UI animations",     "Wrapper/UiAnimations",   C_bool,          "true"),
  O_CHOICE("Sound effects",     "Wrapper/UiSounds",       C_bool,          "true"),
#if defined(__SWITCH2__)
  O_CHOICE("Joy-Con mouse",     "Wrapper/JoyConMouse",    C_bool,          "true"),
#endif
  O_CHOICE("Check updates at boot", "Wrapper/CheckUpdatesAtBoot", C_bool,   "true"),
};
struct Screen { const char *title; const Opt *opts; int n; };
static const Screen g_screens[SCR_COUNT] = {
  { "CPU / Emulation",   S_cpu,      (int)(sizeof(S_cpu)/sizeof(Opt)) },
  { "Graphics",          S_graphics, (int)(sizeof(S_graphics)/sizeof(Opt)) },
  { "Frame Generation",  S_framegen, (int)(sizeof(S_framegen)/sizeof(Opt)) },
  { "Audio",             S_audio,    (int)(sizeof(S_audio)/sizeof(Opt)) },
  { "Overlay",           S_overlay,  (int)(sizeof(S_overlay)/sizeof(Opt)) },
  { "Controller / Input / Accessories", S_input, (int)(sizeof(S_input)/sizeof(Opt)) },
};

struct SettingHelpEntry {
  const char *key;
  const char *kind;
  const char *text;
};

/* Keep the SDL launcher descriptions beside the options they document.  This
 * gives global and per-game settings the same contextual help without adding
 * settings belonging to another emulator. */
static const SettingHelpEntry SETTING_HELP[] = {
#ifdef __SWITCH2__
  {CPU_BOOST_KEY, "Console clocks", "Keeps CPU boost active throughout the game. It raises the CPU clock and lowers the GPU clock. The quick menu can change it for the current session."},
#endif
  {"cpuMode", "CPU emulation",
   "Selects how Cemu executes the Wii U CPU. The multi-core recompiler is fastest on Switch. Use single-core only for compatibility testing; the interpreter is extremely slow and intended for debugging."},
  {"TimerShiftFactor", "Game timing / compatibility",
   "Changes the speed of the emulated CPU timer without increasing the Switch CPU clock. Some game-specific fixes need a different timer rate, but the normal 1x value is the safest default."},
  {"H264HardwareDecode", "Video playback",
   "Uses the Switch hardware video decoder for Wii U H.264 movies. Disable it only when troubleshooting broken or missing in-game video playback."},

  {"Wrapper/Renderer", "Display backend",
   "Selects Vulkan, native " DEKO3D_NAME ", or OpenGL. LSFG frame generation is available with Vulkan and " DEKO3D_NAME "."},

  {"VSync", "Presentation",
   "Synchronizes completed frames to the display refresh to reduce tearing. It can add latency or expose performance drops when a game cannot maintain its target frame rate."},
  {"TripleBuffer", "Presentation / performance",
   "Keeps a third Vulkan swapchain image available while another frame is being displayed. This can make presentation steadier under load, at the cost of some memory and potentially more latency."},
  {"AsyncCompile", "Shader compilation",
   "Compiles shaders asynchronously to reduce long gameplay stalls. Newly encountered effects may be missing briefly while their shaders finish compiling."},
  {"vkAccurateBarriers", "Graphics compatibility",
   "Uses more accurate Vulkan synchronization between rendering operations. Keep it enabled for correct effects; disabling it may improve performance slightly but can cause game-specific rendering errors."},
  {"UpscaleFilter", "Image scaling",
   "Selects the filter used when the Wii U image is enlarged to the Switch display. Nearest is sharp and pixelated, while the other filters trade sharpness for smoother scaling."},
  {"DownscaleFilter", "Image scaling",
   "Selects the filter used when an image must be reduced. The choice changes sharpness and aliasing but does not change the game's internal rendering resolution."},
  {"FullscreenScaling", "Display aspect ratio",
   "Keep aspect ratio preserves the game's intended shape and may leave borders. Stretch fills the output but can distort the image."},
  {"GamePadLayout", "Wii U GamePad display",
   "Chooses whether to show the TV view, the GamePad view, or both views in a split layout. Composite layouts reduce the space available to each screen."},
#if defined(__SWITCH2__)
  {"Wrapper/GameShareSwap", "GamePad GameShare",
   "Press Minus on a game to play it with another Nintendo Switch or Switch 2 console. Chooses what the other console shows and plays: the GamePad, or the TV as player 2 while this console shows the GamePad. The quick menu of either console can change it during play."},
#endif

  {"Wrapper/AudioBackend", "Audio backend",
   "Audio renderer mixes the TV and GamePad streams on the Switch's audio DSP. Audio out mixes them on a CPU core instead; use it if a game has no sound or crackles with the audio renderer."},
  {"TVVolume", "Audio output",
   "Sets the volume of the emulated Wii U TV audio stream sent to the Switch output."},
  {"PadAudio", "Wii U GamePad audio",
   "Enables the separate audio stream that Wii U software sends to the GamePad. Disable it when duplicated TV and GamePad sound is unwanted."},
  {"PadVolume", "Wii U GamePad audio",
   "Sets the volume of the emulated GamePad audio stream when GamePad audio is enabled."},
  {"AudioDelay", "Audio latency / stability",
   "Controls Cemu's audio buffer target. Lower values reduce latency but can crackle when emulation is uneven; higher values are more stable but respond later."},

  {"Wrapper/LSFGEnabled", "Frame generation",
   "Prepares LSFG optical-flow frame generation (2x-4x Fixed or Adaptive) at launch so it can be toggled in the quick menu. It creates intermediate display frames without increasing emulation speed and may add artifacts or latency. Available with Vulkan and " DEKO3D_NAME "."},
  {"Wrapper/LSFGMode", "Frame generation mode",
   "Adaptive dynamically adjusts generated frames (including fractional cadence) to hit the display refresh rate or chosen target FPS. Fixed applies a constant 2x-4x multiplier with PAL 25/50 and NTSC 30/60 cadence handling."},
  {"Wrapper/LSFGMultiplier", "Frame generation multiplier",
   "Total output multiplier used in Fixed mode (2x, 3x, or 4x). Higher multipliers generate more intermediate frames and require more GPU time and memory."},
  {"Wrapper/LSFGTargetFps", "Adaptive target",
   "Target output frame rate used in Adaptive mode. Auto follows the active display refresh rate (60 Hz on Switch, 60/120 Hz on Switch 2)."},
  {"Wrapper/LSFGFlowScale", "Frame generation quality",
   "Sets the resolution used for optical-flow analysis. Quarter resolution uses the least GPU time and memory and suits the Switch; Half resolution keeps more motion detail and is the Switch 2 default; Full resolution keeps the most and costs the most."},
  {"Wrapper/LSFGPerformance", "Frame generation performance",
   "Uses LSFG's lighter performance-oriented processing path. Disable it only when you prefer image quality and have enough GPU headroom."},
#if defined(__SWITCH2__)
  {"Wrapper/LSFGFp16", "Frame generation precision",
   "Enables half-precision (FP16) optical-flow execution on Switch 2 to reduce GPU bandwidth and memory overhead. Applied at game launch (falls back to FP32 automatically if unsupported)."},
  {"Wrapper/LSFG120Hz", "Frame generation",
   "Docked, switches the output to 120 Hz (1440p or 1080p, the TV's 120 Hz mode) so that frame generation can lift 50/60 FPS games toward 120. It is used only while the game runs at 50/60 FPS. Off, the output stays at the TV's resolution (up to 4K at 60 Hz). Handheld always runs at 120 Hz."},
#endif
  {"Wrapper/MakoScaler", "Spatial upscaler",
   "Enables the open-source MAKO spatial scaler (9-tap sharpened cubic reconstruction with anti-ringing and local sharpening) when upscaling to the display. Works independently of Lossless.dll on Vulkan and " DEKO3D_NAME "."},
  {"Wrapper/MakoScalerSharpness", "Spatial upscaler",
   "Controls the local unsharp-mask intensity applied by the MAKO spatial scaler (0% disables sharpening; default 50%)."},
  {"Wrapper/MakoSMAA", "Post-process anti-aliasing",
   "Enables open-source SMAA 1x (HIGH) morphological anti-aliasing before scaling. Works independently of Lossless.dll on Vulkan and " DEKO3D_NAME "."},

  {"OverlayFPS", "Performance display",
   "Shows Cemu's frame-rate counter during gameplay."},
  {"OverlayPosition", "Performance display",
   "Chooses where Cemu's on-screen performance overlay is drawn. Disabled hides the overlay and its FPS counter."},
  {"NotifShaderCompile", "Shader compilation",
   "Shows a notification while Cemu is compiling shaders so brief stutter or temporarily missing effects can be identified."},

  {"in_type", "Emulated controller",
   "Selects the Wii U controller type presented to the game. Wii U GamePad is required by games that use its screen, microphone, or touch features."},
  {"in_secondary_type", "Additional controllers",
   "Selects the controllers for players 2-8. Choose Wii Remote for MotionPlus games alongside the GamePad."},
  {"in_players", "Controller input",
   "Sets how many active emulated controller slots Cemu creates for local multiplayer."},
  {"in_rumble", "Controller feedback",
   "Forwards supported Wii U controller vibration effects to the connected Switch controller."},
  {"in_deadzone", "Analog input",
   "Sets how far an analog stick must move before Cemu accepts input. Raise it to prevent drift; lower it for quicker response."},
#if defined(__SWITCH2__)
  {"in_joycon_mouse", "Controller input",
   "Lets a Joy-Con set down on a surface move a pointer on the GamePad screen (Switch 2). ZL or ZR touches the screen while the pointer is in use."},
#endif

  {"UsbSkylanders", "Emulated USB accessory",
   "Enables Cemu's virtual Skylanders Portal for games that communicate with that USB accessory."},
  {"UsbInfinity", "Emulated USB accessory",
   "Enables Cemu's virtual Disney Infinity Base for games that communicate with that USB accessory."},
  {"UsbDimensions", "Emulated USB accessory",
   "Enables Cemu's virtual LEGO Dimensions Toy Pad for games that communicate with that USB accessory."},

  {"console_language", "Wii U system language",
   "Sets the language reported by the emulated Wii U console. Auto follows the Switch system language when Cemu supports it; games may need to be restarted after a change."},

  {"Wrapper/Language", "Launcher language",
   "Selects the language used by the SDL launcher. System follows the Switch console language; technical emulator names and identifiers remain unchanged for accuracy."},

  {"Wrapper/Theme", "Launcher appearance",
   "Changes the SDL launcher's background and visual theme. It does not affect gameplay rendering."},
  {"Wrapper/StartPage", "Library layout",
   "Chooses the tab the launcher opens on. The game you played last is selected."},
  {"Wrapper/GridColumns", "Library layout",
   "Sets how many game covers are displayed across each library row. More columns make each cover smaller."},
  {"Wrapper/GridRows", "Library layout",
   "Sets how many rows of game covers are displayed on each library page. More rows make each cover smaller."},
  {"Wrapper/ShowGameTitles", "Library layout",
   "Shows or hides game names below their cover artwork in the launcher library."},
  {"Wrapper/ShowRegionFlags", "Library layout",
   "Shows or hides the region flag in the top-left corner of each game cover."},
  {"Wrapper/ShowCustomSettingsBadges", "Library layout",
   "Shows or hides the square badge on games that have per-game settings. The settings themselves are not changed."},
  {"Wrapper/UiAnimations", "Launcher appearance",
   "Enables launcher transitions, moving highlights, and animated theme effects."},
  {"Wrapper/UiSounds", "Launcher audio",
   "Enables navigation, confirmation, and back sound effects in the SDL launcher."},
#if defined(__SWITCH2__)
  {"Wrapper/JoyConMouse", "Launcher input",
   "Lets a Joy-Con set down on a surface move a cursor in the launcher (Switch 2). Turn it off to keep the Joy-Con's shoulder buttons for the launcher only."},
#endif
  {"Wrapper/CheckUpdatesAtBoot", "Launcher updates",
   "Checks for a newer Cemu-nx release when the SDL launcher starts. The result appears in Launcher settings."},
};

struct SettingHelpInfo {
  const char *kind;
  std::string text;
};

static SettingHelpInfo settingHelpFor(const Opt &option) {
  if(option.key){
    for(const SettingHelpEntry &entry:SETTING_HELP)
      if(!strcmp(entry.key,option.key)) return {entry.kind,entry.text};
  }
  if(option.type==OT_ACTION && option.label && !strcmp(option.label,"Control mapping"))
    return {"Controller mapping",
            "Opens the press-to-bind screen for every Wii U controller input. Select a control, then press the Switch button or trigger that should activate it."};
  if(option.type==OT_STATUS && option.key && !strcmp(option.key,"cpu-cores"))
    return {"Measured value",
            "How many of the console's four CPU cores this process is allowed to use. A HOME Menu shortcut grants all four; launching through the album applet grants three and leaves core 3 idle. Install the shortcut from the applet-mode installer to get the fourth core."};
  if(option.type==OT_STATUS)
    return {"Required component",
            "Shows whether the Lossless Scaling frame-generation library is installed. LSFG cannot be enabled until Lossless.dll is copied to sdmc:/config/lsfg/."};
  return {"Missing exact help",
          "This launcher build is missing reviewed help for this setting."};
}

static void detectSystemLanguage() {
  if(R_FAILED(setInitialize())) return;
  u64 code=0;
  SetLanguage language=SetLanguage_ENUS;
  Result result=setGetSystemLanguage(&code);
  if(R_SUCCEEDED(result)) result=setMakeLanguage(code,&language);
  setExit();
  if(R_FAILED(result)) return;

  switch(language){
    case SetLanguage_JA: g_systemCemuLanguage=0; g_systemLanguageName="Japanese"; break;
    case SetLanguage_FR: case SetLanguage_FRCA: g_systemCemuLanguage=2; g_systemLanguageName="French"; break;
    case SetLanguage_DE: g_systemCemuLanguage=3; g_systemLanguageName="German"; break;
    case SetLanguage_IT: g_systemCemuLanguage=4; g_systemLanguageName="Italian"; break;
    case SetLanguage_ES: case SetLanguage_ES419: g_systemCemuLanguage=5; g_systemLanguageName="Spanish"; break;
    case SetLanguage_ZHCN: case SetLanguage_ZHHANS: g_systemCemuLanguage=6; g_systemLanguageName="Chinese"; break;
    case SetLanguage_KO: g_systemCemuLanguage=7; g_systemLanguageName="Korean"; break;
    case SetLanguage_NL: g_systemCemuLanguage=8; g_systemLanguageName="Dutch"; break;
    case SetLanguage_PT: case SetLanguage_PTBR: g_systemCemuLanguage=9; g_systemLanguageName="Portuguese"; break;
    case SetLanguage_RU: g_systemCemuLanguage=10; g_systemLanguageName="Russian"; break;
    case SetLanguage_ZHTW: case SetLanguage_ZHHANT: g_systemCemuLanguage=11; g_systemLanguageName="Taiwanese"; break;
    default: g_systemCemuLanguage=1; g_systemLanguageName="English"; break;
  }
}

static void commitAll() {
  for (int s = 0; s < SCR_COUNT; s++)
    for (int i = 0; i < g_screens[s].n; i++) {
      const Opt &o = g_screens[s].opts[i];
      if (o.type == OT_STATUS || !o.key || !o.def) continue;
      // Both consoles share launcher.ini and default to different LSFG flows: keep it unset until chosen.
      if (!strcmp(o.key, "Wrapper/LSFGFlowScale") && !storeGet(*g_active, o.key, nullptr)) continue;
      std::string v = iniGet(o.key, o.def);
      iniSet(o.key, v.c_str());
    }
}

static std::vector<CemuKV> buildEffectiveSettings(const std::string &gameKey) {
  Store perGame;
  if (!gameKey.empty()) {
    const std::string path = std::string(GAMECFG_DIR) + "/" + gameKey + ".ini";
    if (regularFileExists(path))
      storeLoad(perGame, path.c_str());
  }
  std::vector<CemuKV> out;
  for (int s = 0; s < SCR_COUNT; s++)
    for (int i = 0; i < g_screens[s].n; i++) {
      const Opt &o = g_screens[s].opts[i];
      if (!o.key) continue;
#ifdef __SWITCH2__
      if (strcmp(o.key,CPU_BOOST_KEY)==0) {
        out.push_back({o.key,!strcmp(storeGet(g_global,o.key,o.def),"true")?"true":"false"});
        continue;
      }
#endif
      const char *v = nullptr;
      for (auto &e : perGame.kv)  if (e.k == o.key) { v = e.v.c_str(); break; }
      if (!v) for (auto &e : g_global.kv) if (e.k == o.key) { v = e.v.c_str(); break; }
      out.push_back({ o.key, v ? v : (o.def ? o.def : "") });
    }
  for (const auto &mapping : C_inputMappings) {
    const char *value = nullptr;
    for (auto &entry : perGame.kv) if (entry.k == mapping.key) { value = entry.v.c_str(); break; }
    if (!value) for (auto &entry : g_global.kv) if (entry.k == mapping.key) { value = entry.v.c_str(); break; }
    out.push_back({mapping.key, value ? value : mapping.def});
  }
  { const char *v = nullptr;
    for (auto &e : g_global.kv) if (e.k == "console_language") { v = e.v.c_str(); break; }
    std::string language=v?v:"-1";
    if(language=="-1") language=std::to_string(g_systemCemuLanguage);
    out.push_back({ "console_language", std::move(language) }); }
  return out;
}

static bool writeInputIni(const std::vector<CemuKV> &eff) {
  std::string text = "[controller]\n";
  text += "type = " + std::string(cemuKVGet(eff, "in_type", "GamePad")) + "\n";
  text += "secondary_type = " + std::string(cemuKVGet(eff, "in_secondary_type", "Pro")) + "\n";
  text += "players = " + std::string(cemuKVGet(eff, "in_players", "1")) + "\n";
  text += "rumble = ";
  text += (strcmp(cemuKVGet(eff, "in_rumble", "true"), "true") == 0 ? "on\n" : "off\n");
  text += "deadzone = " + std::string(cemuKVGet(eff, "in_deadzone", "15")) + "\n";
#if defined(__SWITCH2__)
  text += "joycon_mouse = ";
  text += (strcmp(cemuKVGet(eff, "in_joycon_mouse", "true"), "true") == 0 ? "on\n" : "off\n");
#endif
  text += "[map]\n";
  for (const auto &mapping : C_inputMappings)
    text += std::string(mapping.emu) + " = " + cemuKVGet(eff, mapping.key, mapping.def) + "\n";
  return writeAtomicText("sdmc:/switch/cemu/input.ini", text);
}

static bool appendHandoffValue(std::string &text, const char *key, const std::string &value) {
  if (value.find_first_of("\r\n") != std::string::npos)
    return false;
  text += key;
  text += '=';
  text += value;
  text += '\n';
  return true;
}

static const char *ENABLED_PACKS_FILE = "sdmc:/switch/cemu/enabled_packs.txt";
static bool readEnabledPacks(std::vector<CemuGraphicPack> &out) {
  out.clear();
  if (!recoverAtomicFile(ENABLED_PACKS_FILE)) return false;
  FILE *f = fopen(ENABLED_PACKS_FILE, "r");
  if (!f) return errno == ENOENT;
  char line[4096];
  bool ok = true;
  while (fgets(line, sizeof(line), f)) {
    if (!strchr(line, '\n') && !feof(f)) { ok = false; break; }
    std::string s = line;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    if (s.empty()) continue;
    CemuGraphicPack pk;
    size_t start = 0; bool first = true;
    for (;;) {
      size_t tab = s.find('\t', start);
      std::string field = s.substr(start, tab == std::string::npos ? std::string::npos : tab - start);
      if (first) {
        pk.rulesRel = (field.rfind("sdmc:", 0) == 0) ? field : (std::string(DATA_DIR) + "/" + field);
        first = false; }
      else if (!field.empty()) { size_t eq = field.find('='); if (eq != std::string::npos) pk.presets.push_back({field.substr(0, eq), field.substr(eq + 1)}); }
      if (tab == std::string::npos) break;
      start = tab + 1;
    }
    if (!pk.rulesRel.empty()) out.push_back(std::move(pk));
  }
  if (ferror(f) || fclose(f) != 0) ok = false;
  if (!ok) out.clear();
  return ok;
}

static SDL_Window   *g_win = nullptr;
static SDL_Renderer *g_ren = nullptr;
// The system font, opened at the sizes the pages use.
static PlFontData g_fontData{};
static std::map<int, TTF_Font*> g_fonts;
static PlSharedFontType g_requestedFontType = PlSharedFontType_Total;
static SDL_Texture  *g_logo = nullptr;
static int SW = 1280, SH = 720;
static int g_outputW = 1280, g_outputH = 720;
static float g_uiScale = 1.0f;    // output pixels per logical unit
static float g_fontScale = 1.0f;  // scale the currently loaded fonts were opened at
static bool g_presentVsync = false;

static void configureLauncherScale(){
  SW=1280; SH=720;
  if(g_outputW<1) g_outputW=1280;
  if(g_outputH<1) g_outputH=720;
  g_uiScale=std::min(g_outputW/1280.0f,g_outputH/720.0f);
  ui::SetOutput((float)SW,(float)SH,g_uiScale);
  if(!g_ren) return;
  SDL_RenderSetViewport(g_ren,nullptr);
  SDL_RenderSetScale(g_ren,g_uiScale,g_uiScale);
}
static bool g_romfsReady = false;
static bool g_sdlReady = false;
static bool g_ttfReady = false;
static bool g_imgReady = false;
static bool g_plReady = false;
static bool g_griddbReady = false;
static bool g_storageSocketReady = false;
static std::string g_updateNoticeTag;
static std::string g_updateNotifiedTag;
static Uint32 g_updateNoticeUntil = 0;

enum class LauncherTheme { WiiU, Classic };
static LauncherTheme g_launcherTheme = LauncherTheme::WiiU;
static bool g_uiAnimations = true;
static bool g_showGameTitles = true;
static bool g_showRegionFlags = true;
static bool g_showCustomSettingsBadges = true;
static int g_gridColumns = 5;
static int g_gridRows = 2;
static SDL_Texture *g_glowTexture = nullptr;

static constexpr SDL_Color COL_BG = {0,8,16,255};

static SDL_FRect pixelAlignedRect(int x,int y,int w,int h){
  float sx=1,sy=1; if(g_ren) SDL_RenderGetScale(g_ren,&sx,&sy);
  if(sx<=0) sx=1;
  if(sy<=0) sy=1;
  const float left=std::round(x*sx),top=std::round(y*sy);
  return {left/sx,top/sy,(std::round((x+w)*sx)-left)/sx,(std::round((y+h)*sy)-top)/sy};
}
static void fillRect(int x,int y,int w,int h, SDL_Color c){
  if(w<=0||h<=0) return;
  const SDL_FRect r=pixelAlignedRect(x,y,w,h);
  SDL_SetRenderDrawColor(g_ren,c.r,c.g,c.b,c.a); SDL_RenderFillRectF(g_ren,&r);
}

// Layout uses 720p coordinates; text textures retain the output resolution.
static int fontMetric(int pixels){ return (int)std::ceil(pixels/g_fontScale); }

// What a tap on the button hints of this frame presses. clearUiBackground() empties it.
static std::vector<std::pair<SDL_FRect,int>> g_footHits;

struct TextKey {
  TTF_Font *font;
  Uint32 color;
  std::string text;
  bool operator==(const TextKey &other) const {
    return font == other.font && color == other.color && text == other.text;
  }
};

struct TextKeyHash {
  size_t operator()(const TextKey &key) const {
    size_t hash = std::hash<std::string>{}(key.text);
    hash ^= std::hash<TTF_Font *>{}(key.font) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    hash ^= std::hash<Uint32>{}(key.color) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    return hash;
  }
};

struct TextEntry {
  SDL_Texture *texture;
  float width;
  float height;
  size_t bytes;
  Uint64 use;
};

struct MetricKey {
  TTF_Font *font;
  std::string text;
  bool operator==(const MetricKey &other) const { return font == other.font && text == other.text; }
};

struct MetricKeyHash {
  size_t operator()(const MetricKey &key) const {
    size_t hash = std::hash<std::string>{}(key.text);
    return hash ^ (std::hash<TTF_Font *>{}(key.font) + 0x9e3779b9 + (hash << 6) + (hash >> 2));
  }
};

struct MetricEntry { int width; Uint64 use; };

static std::unordered_map<TextKey, TextEntry, TextKeyHash> g_textCache;
static std::unordered_map<MetricKey, MetricEntry, MetricKeyHash> g_metricCache;
static size_t g_textCacheBytes = 0;
static Uint64 g_textUseSerial = 0;
static constexpr size_t TEXT_CACHE_LIMIT = 512;
static constexpr size_t TEXT_CACHE_BYTES = 12 * 1024 * 1024;   // for text up to 1080p: see textCacheBytes
static constexpr size_t METRIC_CACHE_LIMIT = 2048;

static Uint32 packColor(SDL_Color color) {
  return (Uint32)color.r | ((Uint32)color.g << 8) | ((Uint32)color.b << 16) | ((Uint32)color.a << 24);
}

static void rememberTextMetric(TTF_Font *font, const std::string &text, int width) {
  MetricKey key{font, text};
  auto found = g_metricCache.find(key);
  if (found != g_metricCache.end()) {
    found->second.width = width;
    found->second.use = ++g_textUseSerial;
    return;
  }
  if (g_metricCache.size() >= METRIC_CACHE_LIMIT) {
    auto victim = g_metricCache.begin();
    for (auto it = std::next(g_metricCache.begin()); it != g_metricCache.end(); ++it)
      if (it->second.use < victim->second.use) victim = it;
    g_metricCache.erase(victim);
  }
  g_metricCache.emplace(std::move(key), MetricEntry{width, ++g_textUseSerial});
}

// Text textures are at output resolution: scale the 1080p budget by area.
static size_t textCacheBytes() {
  const float scale = std::max(1.5f, g_fontScale) / 1.5f;
  return (size_t)((float)TEXT_CACHE_BYTES * scale * scale);
}

static void evictTextEntries(size_t incomingBytes) {
  const size_t budget = textCacheBytes();
  while (!g_textCache.empty() &&
         (g_textCache.size() >= TEXT_CACHE_LIMIT || g_textCacheBytes > budget - incomingBytes)) {
    auto victim = g_textCache.begin();
    for (auto it = std::next(g_textCache.begin()); it != g_textCache.end(); ++it)
      if (it->second.use < victim->second.use) victim = it;
    SDL_DestroyTexture(victim->second.texture);
    g_textCacheBytes -= victim->second.bytes;
    g_textCache.erase(victim);
  }
}

static void clearTextCaches() {
  for (auto &entry : g_textCache) SDL_DestroyTexture(entry.second.texture);
  g_textCache.clear();
  g_metricCache.clear();
  g_textCacheBytes = 0;
  g_textUseSerial = 0;
}

static bool normalizeLauncherTheme(Store &values) {
  const std::string theme=storeGet(values,"Wrapper/Theme","wiiu");
  if(theme=="wiiu"||theme=="classic") return false;
  storeSet(values,"Wrapper/Theme","wiiu");
  return true;
}

static void applyLauncherAppearance() {
  LauncherTheme previous = g_launcherTheme;
  const char *theme = storeGet(g_global, "Wrapper/Theme", "wiiu");
  g_launcherTheme = !strcmp(theme,"classic") ? LauncherTheme::Classic : LauncherTheme::WiiU;
  normalizeLauncherTheme(g_global);
  g_uiAnimations = strcmp(storeGet(g_global, "Wrapper/UiAnimations", "true"), "false") != 0;
  g_showGameTitles = strcmp(storeGet(g_global, "Wrapper/ShowGameTitles", "true"), "false") != 0;
  g_showRegionFlags = strcmp(storeGet(g_global, "Wrapper/ShowRegionFlags", "true"), "false") != 0;
  g_showCustomSettingsBadges =
      strcmp(storeGet(g_global, "Wrapper/ShowCustomSettingsBadges", "true"), "false") != 0;
  g_gridColumns = std::max(3, std::min(8, atoi(storeGet(g_global, "Wrapper/GridColumns", "5"))));
  g_gridRows = std::max(1, std::min(3, atoi(storeGet(g_global, "Wrapper/GridRows", "2"))));

  ui::SetAnimations(g_uiAnimations);
  if (previous != g_launcherTheme && g_ren)
    clearTextCaches();
}

static void ensureGlowTexture() {
  if (g_glowTexture || !g_ren) return;
  constexpr int size=256;
  SDL_Surface *surface=SDL_CreateRGBSurfaceWithFormat(0,size,size,32,SDL_PIXELFORMAT_RGBA32);
  if(!surface) return;
  if(SDL_LockSurface(surface)==0){
    for(int y=0;y<size;y++){
      auto *row=(Uint32*)((Uint8*)surface->pixels+y*surface->pitch);
      for(int x=0;x<size;x++){
        float dx=(x-(size-1)*0.5f)/(size*0.5f),dy=(y-(size-1)*0.5f)/(size*0.5f);
        float distance=sqrtf(dx*dx+dy*dy);
        float strength=distance>=1.f?0.f:1.f-distance;
        Uint8 alpha=(Uint8)(255.f*strength*strength);
        row[x]=SDL_MapRGBA(surface->format,255,255,255,alpha);
      }
    }
    SDL_UnlockSurface(surface);
    g_glowTexture=SDL_CreateTextureFromSurface(g_ren,surface);
    if(g_glowTexture) SDL_SetTextureBlendMode(g_glowTexture,SDL_BLENDMODE_BLEND);
  }
  SDL_FreeSurface(surface);
}

static bool hasAnimatedBackground() { return g_launcherTheme==LauncherTheme::WiiU; }

static void drawBackgroundParticles(float time,SDL_Color color,int count,float speed) {
  for(int i=0;i<count;i++){
    float travel=fmodf(i*0.371f+time*speed*(0.65f+(i%5)*0.11f),1.12f)-0.06f;
    float y=fmodf(i*0.217f+0.11f*sinf(time*0.29f+i*1.73f),1.f);
    float pulse=0.45f+0.55f*sinf(time*(0.9f+(i%4)*0.17f)+i);
    Uint8 alpha=(Uint8)(color.a*(0.55f+0.45f*pulse));
    int size=(i%9==0)?3:2;
    fillRect((int)(travel*SW),(int)(y*SH),size,size,(SDL_Color){color.r,color.g,color.b,alpha});
  }
}

static Uint8 blendChannel(Uint8 first,Uint8 second,float amount) {
  return (Uint8)(first+(second-first)*std::clamp(amount,0.f,1.f));
}

// A ring (or part of one) between two radii, as one triangle strip.
static void drawRingArc(float centerX,float centerY,float inner,float outer,float from,float to,int segments,
                        SDL_Color color) {
  constexpr int maxSegments=24;
  if(segments<1||segments>maxSegments||outer<=0.f) return;
  std::array<SDL_Vertex,(maxSegments+1)*2> vertices;
  std::array<int,maxSegments*6> indices;
  int vertex=0,index=0;
  for(int segment=0;segment<=segments;segment++){
    const float angle=from+(to-from)*segment/segments,x=cosf(angle),y=sinf(angle);
    vertices[vertex++]={{centerX+x*inner,centerY+y*inner},color,{0,0}};
    vertices[vertex++]={{centerX+x*outer,centerY+y*outer},color,{0,0}};
  }
  for(int segment=0;segment<segments;segment++){
    const int a=segment*2,b=a+1,c=a+2,d=a+3;
    for(const int corner:{a,b,c,c,b,d}) indices[index++]=corner;
  }
  SDL_RenderGeometry(g_ren,nullptr,vertices.data(),vertex,indices.data(),index);
}

static void drawBubble(int centerX,int centerY,int radius,Uint8 alpha) {
  if(radius<3||alpha==0) return;
  if(g_glowTexture){
    SDL_SetTextureColorMod(g_glowTexture,90,205,255);
    SDL_SetTextureAlphaMod(g_glowTexture,(Uint8)(alpha/5));
    SDL_Rect glow={centerX-radius*2,centerY-radius*2,radius*4,radius*4};
    SDL_RenderCopy(g_ren,g_glowTexture,nullptr,&glow);
  }
  // Triangle strips: SDL draws a scaled line one rectangle per pixel.
  drawRingArc((float)centerX,(float)centerY,radius-1.5f,radius+0.5f,0.f,6.2831853f,24,
              (SDL_Color){124,220,255,alpha});
  drawRingArc((float)centerX,(float)centerY,radius-0.5f,radius+0.5f,3.55f,3.55f+5*0.13f,5,
              (SDL_Color){235,252,255,(Uint8)std::min(255,(int)alpha+55)});
}

static void drawBubblesBackground(float time) {
  const SDL_Color top={20,126,169,255},middle={4,54,82,255},bottom={0,5,11,255};
  constexpr int bands=56;
  for(int band=0;band<bands;band++){
    float y=(band+0.5f)/bands;
    SDL_Color color{};
    if(y<0.58f){
      float amount=y/0.58f;
      color={blendChannel(top.r,middle.r,amount),blendChannel(top.g,middle.g,amount),blendChannel(top.b,middle.b,amount),255};
    } else {
      float amount=(y-0.58f)/0.42f;
      color={blendChannel(middle.r,bottom.r,amount),blendChannel(middle.g,bottom.g,amount),blendChannel(middle.b,bottom.b,amount),255};
    }
    int y0=band*SH/bands,y1=(band+1)*SH/bands;
    fillRect(0,y0,SW,y1-y0,color);
  }

  if(g_glowTexture){
    SDL_SetTextureColorMod(g_glowTexture,118,225,255);
    SDL_SetTextureAlphaMod(g_glowTexture,105);
    SDL_Rect surface={-SW/6,-SH/3,SW*4/3,SH*2/3};
    SDL_RenderCopy(g_ren,g_glowTexture,nullptr,&surface);
    for(int ray=0;ray<7;ray++){
      float sway=sinf(time*(0.10f+ray*0.013f)+ray*1.31f);
      int width=SW*(11+(ray%3)*3)/100;
      int x=SW*(8+ray*14)/100+(int)(sway*SW*0.025f)-width/2;
      SDL_Rect shaft={x,-SH/3,width,SH*4/3};
      SDL_SetTextureAlphaMod(g_glowTexture,(Uint8)(23+(ray%3)*7));
      SDL_RenderCopyEx(g_ren,g_glowTexture,nullptr,&shaft,-9.0+ray*2.7+sway*2.0,nullptr,SDL_FLIP_NONE);
    }
  }

  for(int index=0;index<18;index++){
    float progress=fmodf(index*0.173f+time*(0.038f+(index%5)*0.007f),1.18f);
    float y=1.08f-progress;
    float x=0.05f+fmodf(index*0.283f,0.90f)+0.032f*sinf(time*(0.31f+(index%4)*0.04f)+index);
    float fade=std::min(std::clamp((1.10f-y)*5.f,0.f,1.f),std::clamp((y+0.12f)*6.f,0.f,1.f));
    int radius=(int)(SH*(0.009f+(index%6)*0.0042f));
    if(index%11==0) radius=radius*3/2;
    drawBubble((int)(x*SW),(int)(y*SH),radius,(Uint8)(fade*(85+(index%4)*24)));
  }
  drawBackgroundParticles(time,(SDL_Color){164,228,255,62},24,0.008f);
}

static void drawClassicBackground();

static void drawGradient(const SDL_Rect &rect,SDL_Color first,SDL_Color last,bool horizontal=false){
  const float x=(float)rect.x,y=(float)rect.y,w=(float)rect.w,h=(float)rect.h;
  const SDL_Vertex vertices[]={{{x,y},first,{0,0}},{{x+w,y},horizontal?last:first,{0,0}},
    {{x,y+h},horizontal?first:last,{0,0}},{{x+w,y+h},last,{0,0}}};
  const int indices[]={0,1,2,2,1,3};
  SDL_RenderGeometry(g_ren,nullptr,vertices,4,indices,6);
}

static void clearUiBackground() {
  g_footHits.clear();
  SDL_RenderSetClipRect(g_ren,nullptr);
  SDL_SetRenderDrawColor(g_ren,COL_BG.r,COL_BG.g,COL_BG.b,255);
  SDL_RenderClear(g_ren);
  if(g_launcherTheme==LauncherTheme::Classic){ drawClassicBackground(); return; }
  ensureGlowTexture();
  drawBubblesBackground(g_uiAnimations?SDL_GetTicks()/1000.f:0.f);
  if(g_glowTexture){ SDL_SetTextureColorMod(g_glowTexture,255,255,255); SDL_SetTextureAlphaMod(g_glowTexture,255); }
}

static PlSharedFontType requestedLauncherFontType(){
  const std::string_view language=LauncherLocalization::ActiveLanguage();
  if(language=="zh-CN") return PlSharedFontType_ChineseSimplified;
  if(language=="zh-TW") return PlSharedFontType_ChineseTraditional;
  return PlSharedFontType_Standard;
}

static TTF_Font *openLauncherFont(const PlFontData &data,int size,float scale){
  if(!data.address) return nullptr;
  SDL_RWops *memory=SDL_RWFromConstMem(data.address,(int)data.size);
  return memory?TTF_OpenFontRW(memory,1,(int)std::lround(size*scale)):nullptr;
}

static TTF_Font *fontAt(int size){
  const auto [font,added]=g_fonts.try_emplace(size,nullptr);
  if(added) font->second=openLauncherFont(g_fontData,size,g_fontScale);
  return font->second;
}

static void closeLauncherFonts(){
  clearTextCaches();
  for(auto &[size,font]:g_fonts) if(font) TTF_CloseFont(font);
  g_fonts.clear();
}

// Keeps the loaded font when the requested one can't be opened.
static bool loadLauncherFonts(){
  const PlSharedFontType requested=requestedLauncherFontType();
  if(g_requestedFontType==requested&&g_fontScale==g_uiScale) return true;
  PlFontData data{};
  if(R_FAILED(plGetSharedFontByType(&data,requested))||!data.address||!data.size||data.size>INT_MAX) return false;
  constexpr int size=20;
  TTF_Font *font=openLauncherFont(data,size,g_uiScale);
  if(!font) return false;
  closeLauncherFonts();
  g_fonts[size]=font;
  g_fontData=data;
  g_fontScale=g_uiScale;
  g_requestedFontType=requested;
  ui::SetOutput((float)SW,(float)SH,g_uiScale);
  return true;
}

static void drawText(float x,float y,const char*s,int size,SDL_Color c){
  TTF_Font *f=fontAt(size);
  if(!f||!s||!*s) return;
  TextKey key{f,packColor(c),s};
  auto found=g_textCache.find(key);
  if(found!=g_textCache.end()){
    found->second.use=++g_textUseSerial;
    SDL_FRect d={x,y,found->second.width,found->second.height};
    SDL_RenderCopyF(g_ren,found->second.texture,nullptr,&d);
    return;
  }
  SDL_Surface*sf=TTF_RenderUTF8_Blended(f,s,c); if(!sf) return;
  SDL_Texture*t=SDL_CreateTextureFromSurface(g_ren,sf);
  const size_t bytes=(size_t)sf->w*(size_t)sf->h*4;
  const float w=sf->w/g_fontScale,h=sf->h/g_fontScale;
  SDL_FreeSurface(sf);
  if(!t) return;
  rememberTextMetric(f,s,(int)std::ceil(w));
  if(bytes<=textCacheBytes()){
    evictTextEntries(bytes);
    TextEntry entry{t,w,h,bytes,++g_textUseSerial};
    auto inserted=g_textCache.emplace(std::move(key),entry);
    g_textCacheBytes+=bytes;
    SDL_FRect d={x,y,w,h}; SDL_RenderCopyF(g_ren,inserted.first->second.texture,nullptr,&d);
  } else {
    SDL_FRect d={x,y,w,h}; SDL_RenderCopyF(g_ren,t,nullptr,&d); SDL_DestroyTexture(t);
  }
}

static int textWidth(const char*s,int size){
  TTF_Font *f=fontAt(size);
  if(!f||!s||!*s) return 0;
  MetricKey key{f,s}; auto found=g_metricCache.find(key);
  if(found!=g_metricCache.end()){ found->second.use=++g_textUseSerial; return found->second.width; }
  int w=0,h=0; if(TTF_SizeUTF8(f,s,&w,&h)!=0) return 0;
  w=fontMetric(w); rememberTextMetric(f,s,w); return w;
}
static int textHeight(int size){ TTF_Font *font=fontAt(size); return font?fontMetric(TTF_FontHeight(font)):0; }

static void downloadAllCovers();
static void toast(const char *msg);
static void modalMessage(const char *title, const std::vector<std::string> &lines);
static void gfxPackScreen(uint64_t filterTitleId);
static void shaderPacksScreen();
// danger is what the second button does, if that can't be undone. It's red, and isn't selected at first.
static bool confirmBox(const char *title, const std::vector<std::string> &lines,const char *danger=nullptr);
static void runUpdateScreen();
static std::string installedReleaseTag();
static void pollUpdateNotification();
static void drawUpdateNotification();

// What popups are drawn over: the page that opened them, without its hints.
static std::function<void()> g_page;
struct PageScope {
  explicit PageScope(std::function<void()> draw) : previous(std::exchange(g_page,std::move(draw))) {}
  ~PageScope(){ g_page=std::move(previous); }
  PageScope(const PageScope&)=delete;
  PageScope &operator=(const PageScope&)=delete;
  std::function<void()> previous;
};

// The settings while they're open: their categories, beside the page of the selected one.
struct Rail {
  std::vector<ui::Category> categories;   // with their English names, as the detail
  std::string detail;
  std::function<void(int)> info;
  int selected=0;
  bool focused=true;   // the categories have the cursor, and not the page
  int depth=0;         // how many pages are open in the category
  int jump=-1;         // the category to show next
  bool left=false;     // the settings close
};
static Rail *g_rail=nullptr;
static bool railLeaving(){ return g_rail&&(g_rail->jump>=0||g_rail->left); }
// A page that can be open in the settings.
struct SettingsPage {
  SettingsPage(){ if(g_rail) ++g_rail->depth; }
  ~SettingsPage(){ if(g_rail) --g_rail->depth; }
  SettingsPage(const SettingsPage&)=delete;
  SettingsPage &operator=(const SettingsPage&)=delete;
};

static int dropdown(const SDL_FRect &row,const char *const *labels,int count,int current,
                    bool localizeChoices=false);
static void ensureDefaultGameSource();
static void beginScreenFx();
static void drawFadeIn();
static SDL_FRect pagePanel();
static SDL_FRect drawPageFrame(const std::string &title,const std::string &detail={},const std::string &context={});
static SDL_Texture *loadScaledTexture(const std::string &path,int width,int height,bool preserveAspect=false);
static bool g_rescanAfterSettings = false;

struct StaticDialogText {
  std::string value;
  template<size_t N> StaticDialogText(const char (&literal)[N])
      : value(LauncherLocalization::Translate(literal)) {}
  StaticDialogText(const std::string &dynamic) : value(dynamic) {}
  StaticDialogText(std::string &&dynamic) : value(std::move(dynamic)) {}
};

static std::vector<std::string> materializeStaticDialog(
    std::initializer_list<StaticDialogText> lines) {
  std::vector<std::string> result;
  result.reserve(lines.size());
  for(const StaticDialogText &line:lines) result.push_back(line.value);
  return result;
}

template<size_t N>
static void toastStatic(const char (&message)[N]) {
  const std::string localized(LauncherLocalization::Translate(message));
  toast(localized.c_str());
}

template<size_t N>
static void modalMessageStatic(const char (&title)[N],
                               std::initializer_list<StaticDialogText> lines) {
  const std::string localizedTitle(LauncherLocalization::Translate(title));
  modalMessage(localizedTitle.c_str(),materializeStaticDialog(lines));
}

template<size_t N>
static bool confirmBoxStatic(const char (&title)[N],
                             std::initializer_list<StaticDialogText> lines,const char *danger=nullptr) {
  const std::string localizedTitle(LauncherLocalization::Translate(title));
  return confirmBox(localizedTitle.c_str(),materializeStaticDialog(lines),danger);
}

static SDL_Texture *g_flag[4] = { nullptr, nullptr, nullptr, nullptr };
static void fillCircle(int cx,int cy,int r,SDL_Color c){
  SDL_SetRenderDrawColor(g_ren,c.r,c.g,c.b,c.a);
  for(int dy=-r;dy<=r;dy++){ int dx=(int)(sqrt((double)(r*r-dy*dy))+0.5); SDL_RenderDrawLine(g_ren,cx-dx,cy+dy,cx+dx,cy+dy); }
}
static SDL_Texture *makeFlagTex(int region,int W,int H){
  SDL_Texture *t=SDL_CreateTexture(g_ren,SDL_PIXELFORMAT_RGBA8888,SDL_TEXTUREACCESS_TARGET,W,H);
  if(!t) return nullptr;
  SDL_SetTextureBlendMode(t,SDL_BLENDMODE_BLEND);
  SDL_Texture *previous=SDL_GetRenderTarget(g_ren);
  float scaleX=1.0f,scaleY=1.0f;SDL_RenderGetScale(g_ren,&scaleX,&scaleY);
  SDL_SetRenderTarget(g_ren,t);
  SDL_RenderSetScale(g_ren,1.0f,1.0f);
  SDL_SetRenderDrawColor(g_ren,0,0,0,0); SDL_RenderClear(g_ren);
  if(region==3){
    fillRect(0,0,W,H,(SDL_Color){245,245,245,255});
    fillCircle(W/2,H/2,H*30/100,(SDL_Color){188,0,45,255});
  } else if(region==1){
    for(int i=0;i<7;i++) fillRect(0,i*H/7,W,H/7+1,(i%2)?(SDL_Color){235,235,235,255}:(SDL_Color){178,34,52,255});
    fillRect(0,0,W*2/5,(H*4)/7,(SDL_Color){45,50,110,255});
    for(int ry=0;ry<2;ry++)for(int cc=0;cc<3;cc++) fillRect(5+cc*(W*2/5-8)/3,4+ry*8,2,2,(SDL_Color){255,255,255,255});
  } else if(region==2){
    fillRect(0,0,W,H,(SDL_Color){0,51,153,255});
    for(int i=0;i<12;i++){ double a=i*6.28318/12.0; int sx=W/2+(int)(cos(a)*W*0.30), sy=H/2+(int)(sin(a)*H*0.32);
      fillRect(sx-1,sy-1,2,2,(SDL_Color){255,204,0,255}); }
  }
  SDL_SetRenderTarget(g_ren,previous);
  SDL_RenderSetScale(g_ren,scaleX,scaleY);
  return t;
}
static void makeFlags(){ g_flag[1]=makeFlagTex(1,36,24); g_flag[2]=makeFlagTex(2,36,24); g_flag[3]=makeFlagTex(3,36,24); }

struct FootItem { const char *button; const char *label; };

// Returns where the hints can start.
static float drawLauncherMark(){
  int w=0,h=0;
  if(!g_logo||SDL_QueryTexture(g_logo,nullptr,nullptr,&w,&h)!=0||h<1) return ui::Margin();
  const SDL_FRect rect{ui::Margin()-8,SH-76.f,w*60.f/h,60};
  SDL_RenderCopyF(g_ren,g_logo,nullptr,&rect);
  return rect.x+rect.w+24;
}

static void drawFooterHints(const std::vector<FootItem> &items){
  std::vector<ui::Hint> hints;
  for(const FootItem &item:items) hints.push_back({item.button,tr(item.label)});
  const auto boxes=ui::DrawHints(hints,drawLauncherMark(),SH-34.f);
  g_footHits.clear();
  for(size_t index=0;index<items.size();index++){
    const std::string_view button=items[index].button;
    const int pressed=button=="A"?(int)BTN_CONFIRM:button=="B"?(int)BTN_CANCEL:button=="X"?(int)BTN_X:
                      button=="Y"?(int)BTN_Y:button=="+"?(int)SDL_CONTROLLER_BUTTON_START:(int)SDL_CONTROLLER_BUTTON_BACK;
    g_footHits.push_back({boxes[index],pressed});
  }
}

static bool pressFooterButton(int x,int y){
  for(const auto &[box,button]:g_footHits){
    if(!ui::Contains(box,(float)x,(float)y)) continue;
    SDL_Event press{}; press.type=SDL_CONTROLLERBUTTONDOWN;
    press.cbutton.button=(Uint8)button;
    return SDL_PushEvent(&press)==1;
  }
  return false;
}

enum TouchKind { TOUCH_NONE, TOUCH_TAP, TOUCH_SWIPE_L, TOUCH_SWIPE_R, TOUCH_SCROLL_UP, TOUCH_SCROLL_DOWN };
struct TouchG {
  bool active=false, vertical=false;
  SDL_FingerID fid=0;
  float x0=0,y0=0,lastY=0;
  Uint32 t0=0;
};
static TouchG g_touch;
static int g_touchScrollSteps=1;
static TouchKind touchFeed(const SDL_Event &e,int *ox,int *oy){
  const int TAP_MOVE=26, SWIPE_DX=90, SCROLL_STEP=30; const Uint32 TAP_MS=400;
  if(e.type==SDL_FINGERDOWN){
    if(g_touch.active && SDL_GetTicks()-g_touch.t0 < 2000) return TOUCH_NONE;
    g_touch.active=true; g_touch.vertical=false; g_touch.fid=e.tfinger.fingerId;
    g_touch.x0=e.tfinger.x*SW; g_touch.y0=e.tfinger.y*SH; g_touch.lastY=g_touch.y0; g_touch.t0=SDL_GetTicks();
  } else if(e.type==SDL_FINGERMOTION && g_touch.active && e.tfinger.fingerId==g_touch.fid){
    float ux=e.tfinger.x*SW, uy=e.tfinger.y*SH, dx=ux-g_touch.x0, dy=uy-g_touch.y0;
    if(!g_touch.vertical && fabsf(dy)>TAP_MOVE && fabsf(dy)>fabsf(dx)*1.15f) g_touch.vertical=true;
    if(g_touch.vertical){
      float step=uy-g_touch.lastY;
      if(fabsf(step)>=SCROLL_STEP){
        g_touchScrollSteps=std::min(6,std::max(1,(int)(fabsf(step)/SCROLL_STEP)));
        g_touch.lastY=uy;
        if(ox) *ox=(int)ux;
        if(oy) *oy=(int)uy;
        return step<0?TOUCH_SCROLL_UP:TOUCH_SCROLL_DOWN;
      }
    }
  } else if(e.type==SDL_FINGERUP && g_touch.active && e.tfinger.fingerId==g_touch.fid){
    g_touch.active=false;
    float ux=e.tfinger.x*SW, uy=e.tfinger.y*SH, dx=ux-g_touch.x0, dy=uy-g_touch.y0;
    Uint32 dt=SDL_GetTicks()-g_touch.t0;
    if(ox) *ox=(int)ux;
    if(oy) *oy=(int)uy;
    if(g_touch.vertical || (fabsf(dy)>=55 && fabsf(dy)>fabsf(dx)*1.15f)){
      float remaining=uy-g_touch.lastY;
      if(fabsf(remaining)<18 && g_touch.vertical) return TOUCH_NONE;
      g_touchScrollSteps=std::min(6,std::max(1,(int)(fabsf(g_touch.vertical?remaining:dy)/SCROLL_STEP)));
      return (g_touch.vertical?remaining:dy)<0?TOUCH_SCROLL_UP:TOUCH_SCROLL_DOWN;
    }
    if(fabsf(dx)>=SWIPE_DX && fabsf(dx)>fabsf(dy)*1.5f) return dx<0?TOUCH_SWIPE_L:TOUCH_SWIPE_R;
    if(fabsf(dx)<=TAP_MOVE && fabsf(dy)<=TAP_MOVE && dt<=TAP_MS)
      return pressFooterButton((int)ux,(int)uy)?TOUCH_NONE:TOUCH_TAP;
  }
  return TOUCH_NONE;
}

static bool touchScrollList(TouchKind kind,int &sel,int &top,int count,int visible){
  if((kind!=TOUCH_SCROLL_UP && kind!=TOUCH_SCROLL_DOWN) || count<=0) return false;
  const int previous=sel;
  int delta=(kind==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps;
  sel=std::max(0,std::min(count-1,sel+delta));
  if(sel<top) top=sel;
  if(sel>=top+visible) top=sel-visible+1;
  if(top<0) top=0;
  if(sel!=previous) uiAudioPlay(UiSound::Navigate);
  return true;
}

static bool g_stickXLatched=false, g_stickYLatched=false;
static char stickNav(const SDL_Event &e){
  const int TH=18000, DZ=8000;
  if(e.type!=SDL_CONTROLLERAXISMOTION) return 0;
  if(e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTX){
    if(!g_stickXLatched && e.caxis.value<-TH){ g_stickXLatched=true; return 'L'; }
    if(!g_stickXLatched && e.caxis.value> TH){ g_stickXLatched=true; return 'R'; }
    if(e.caxis.value>-DZ && e.caxis.value<DZ) g_stickXLatched=false;
  } else if(e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTY){
    if(!g_stickYLatched && e.caxis.value<-TH){ g_stickYLatched=true; return 'U'; }
    if(!g_stickYLatched && e.caxis.value> TH){ g_stickYLatched=true; return 'D'; }
    if(e.caxis.value>-DZ && e.caxis.value<DZ) g_stickYLatched=false;
  }
  return 0;
}
static void pumpStick(const SDL_Event &e){
  char n=stickNav(e); if(!n) return;
  SDL_Event s; memset(&s,0,sizeof(s));
  s.type=SDL_CONTROLLERBUTTONDOWN;
  s.cbutton.button = n=='U'?SDL_CONTROLLER_BUTTON_DPAD_UP : n=='D'?SDL_CONTROLLER_BUTTON_DPAD_DOWN
                   : n=='L'?SDL_CONTROLLER_BUTTON_DPAD_LEFT : SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
  SDL_PushEvent(&s);
}

static bool g_libraryTriggers[2]={false,false};

static SDL_GameController *g_pad=nullptr;
static bool g_exitRequested=false;
static int g_navHeld=0;
static Uint32 g_navSince=0,g_navLast=0;
static std::deque<SDL_Event> g_waitedEvents;
static Uint32 g_fxT=0,g_redrawUntil=0;
static std::string g_toastMessage;
static Uint32 g_toastUntil=0;

static void openController(int index) {
  if (!g_pad && index >= 0 && SDL_IsGameController(index))
    g_pad = SDL_GameControllerOpen(index);
}

static void closeController() {
  if (!g_pad) return;
  SDL_GameControllerClose(g_pad);
  g_pad = nullptr;
  g_stickXLatched = g_stickYLatched = false;
  g_navHeld = 0;
  g_navSince = g_navLast = 0;
  g_libraryTriggers[0]=g_libraryTriggers[1]=false;
}

static void handleOutputSizeChange() {
  if (!g_ren) return;
  int width=0,height=0;
  if (SDL_GetRendererOutputSize(g_ren,&width,&height)!=0||width<1||height<1) return;
  if (width==g_outputW&&height==g_outputH) return;
  g_outputW=width; g_outputH=height;
  configureLauncherScale();
  if (g_fontScale!=g_uiScale) loadLauncherFonts();
  clearTextCaches();
  g_redrawUntil=SDL_GetTicks()+220;
}

static bool beginUiFrame() {
  if (g_exitRequested) return false;
  if (!appletMainLoop()) {
    g_exitRequested = true;
    return false;
  }
  handleOutputSizeChange();
  if(g_pad&&!SDL_GameControllerGetAttached(g_pad)) closeController();
  pumpCoverDecodeResults();
  ui::BeginFrame();
  return true;
}

static int keyboardNavigationButton(SDL_Keycode key) {
  switch(key){
    case SDLK_RETURN: case SDLK_KP_ENTER: return BTN_CONFIRM;
    case SDLK_ESCAPE: return BTN_CANCEL;
    case SDLK_UP: return SDL_CONTROLLER_BUTTON_DPAD_UP;
    case SDLK_DOWN: return SDL_CONTROLLER_BUTTON_DPAD_DOWN;
    case SDLK_LEFT: return SDL_CONTROLLER_BUTTON_DPAD_LEFT;
    case SDLK_RIGHT: return SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
    case SDLK_PAGEUP: return SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
    case SDLK_PAGEDOWN: return SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
    case SDLK_y: case SDLK_SPACE: return BTN_Y;
    case SDLK_F1: return BTN_X;
    case SDLK_x: return BTN_X;
    default: return -1;
  }
}

static bool pollUiEvent(SDL_Event &event) {
  for (;;) {
    if(!g_waitedEvents.empty()){
      event=g_waitedEvents.front();
      g_waitedEvents.pop_front();
    } else if(!SDL_PollEvent(&event)) return false;
    if(event.type==SDL_WINDOWEVENT&&
       (event.window.event==SDL_WINDOWEVENT_SIZE_CHANGED||
        event.window.event==SDL_WINDOWEVENT_RESIZED)){
      handleOutputSizeChange();
      continue;
    }
    if(event.type==SDL_CONTROLLERBUTTONDOWN||event.type==SDL_CONTROLLERAXISMOTION||
       event.type==SDL_FINGERDOWN||event.type==SDL_FINGERMOTION||event.type==SDL_FINGERUP||
       event.type==SDL_KEYDOWN)
      g_redrawUntil=SDL_GetTicks()+220;
    if (event.type == SDL_QUIT) {
      g_exitRequested = true;
      continue;
    }
    if (event.type == SDL_CONTROLLERDEVICEADDED) {
      openController(event.cdevice.which);
      continue;
    }
    if (event.type == SDL_CONTROLLERDEVICEREMOVED) {
      if (g_pad) {
        SDL_Joystick *joystick = SDL_GameControllerGetJoystick(g_pad);
        if (joystick && SDL_JoystickInstanceID(joystick) == event.cdevice.which)
          closeController();
      }
      continue;
    }
    if(event.type==SDL_KEYDOWN){
      const int button=keyboardNavigationButton(event.key.keysym.sym);
      if(button>=0){
        SDL_Event press{};
        press.type=SDL_CONTROLLERBUTTONDOWN;
        press.cbutton.button=(Uint8)button;
        SDL_PushEvent(&press);
      }
    }
    if (event.type == SDL_CONTROLLERBUTTONDOWN) {
      switch (event.cbutton.button) {
        case BTN_CONFIRM: uiAudioPlay(UiSound::Confirm); break;
        case BTN_CANCEL: uiAudioPlay(UiSound::Back); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
          uiAudioPlay(UiSound::Navigate); break;
        default: break;
      }
    }
    return true;
  }
}

// Wait until input, a worker notification, or the next animated frame.  Static
// screens no longer spin continuously, while animated themes keep a steady
// presentation cadence without the old fixed eight-millisecond busy loop.
static void waitForNextUiFrame(bool forceAnimation=false) {
  for(;;){
    SDL_Event event{};
    const Uint32 now=SDL_GetTicks();
    const bool transientAnimation=g_uiAnimations&&!SDL_TICKS_PASSED(now,g_redrawUntil);
    const bool animate=forceAnimation||ui::Moving()||
                       (g_uiAnimations&&hasAnimatedBackground())||transientAnimation||
                       g_navHeld!=0||g_touch.active;
    int frameDeadline=animate?16:-1;
    if(!g_toastMessage.empty()){
      if(SDL_TICKS_PASSED(now,g_toastUntil)){ g_toastMessage.clear(); return; }
      const int remaining=(int)(g_toastUntil-now);
      frameDeadline=frameDeadline<0?remaining:std::min(frameDeadline,remaining);
    }
    // libnx workers have lower priority; an immediate swap must not starve them.
    if(animate&&g_presentVsync){ SDL_Delay(1); return; }
    const int timeout=frameDeadline<0?250:std::min(frameDeadline,250);
    if(SDL_WaitEventTimeout(&event,timeout)){ g_waitedEvents.push_back(event); return; }
    if(!appletMainLoop()){ g_exitRequested=true; return; }
    if(frameDeadline>=0) return;
  }
}

static void navRepeat(){
  if(!g_pad||!SDL_GameControllerGetAttached(g_pad)) return;
  const int TH=18000;
  int dir=0;
  if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_UP)   || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTY)<-TH) dir=SDL_CONTROLLER_BUTTON_DPAD_UP;
  else if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_DOWN) || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTY)> TH) dir=SDL_CONTROLLER_BUTTON_DPAD_DOWN;
  else if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_LEFT)  || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTX)<-TH) dir=SDL_CONTROLLER_BUTTON_DPAD_LEFT;
  else if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_RIGHT) || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTX)> TH) dir=SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
  Uint32 now=SDL_GetTicks();
  if(dir!=g_navHeld){ g_navHeld=dir; g_navSince=now; g_navLast=now; return; }
  if(!dir) return;
  const Uint32 DELAY=360, RATE=85;
  if(now-g_navSince<DELAY || now-g_navLast<RATE) return;
  g_navLast=now;
  SDL_Event s; memset(&s,0,sizeof(s)); s.type=SDL_CONTROLLERBUTTONDOWN; s.cbutton.button=(Uint8)dir;
  SDL_PushEvent(&s);
}

struct Game {
  std::string path;
  std::string storageId;
  std::string file;
  std::string title;
  std::string key;
  std::string legacyKey;
  uint64_t fingerprint = 0;
  long long fileSize = 0;
  long long modified = 0;
  uint64_t titleId = 0;
  std::string titleIdError;
  std::string iconPath;
  SDL_Texture *cover = nullptr;
  Uint32 coverAt = 0;
  Uint64 coverUse = 0;
  Uint64 coverRequest = 0;
  bool coverQueued = false;
  bool triedCover = false;
  SDL_Texture *background=nullptr;
  Uint64 backgroundUse=0,backgroundRequest=0;
  bool backgroundQueued=false,triedBackground=false;
  bool hasCfg = false;
  int region = 0;
  long long added = 0;
  long long played = 0;
};
static std::string foldedKey(std::string key);
static void releaseGameArtwork(Game &game){
  if(game.cover) SDL_DestroyTexture(game.cover);
  if(game.background) SDL_DestroyTexture(game.background);
  game.cover=game.background=nullptr;
}

static std::vector<Game> g_games;
static std::vector<Game*> g_visibleGames;
static std::unordered_set<std::string> g_favorites;
enum class LibraryView { Recent, All, Favorites };
static LibraryView g_libraryView=LibraryView::All;
static bool g_settingsFocused=false;
static std::array<float,3> g_libraryTabOpen{0,1,0};
static Uint32 g_libraryAnimationTick=0;
static std::array<std::string,3> g_librarySelections;

static Uint64 g_coverUseSerial=0;
static constexpr size_t COVER_CACHE_LIMIT=64;
static constexpr size_t BACKGROUND_CACHE_LIMIT=4;
static std::string g_backgroundTarget,g_backgroundCurrent,g_backgroundPrevious;
static Uint32 g_backgroundSince=0;
static Store g_recent;
static const char *RECENT_INI="sdmc:/switch/cemu/recent.ini";

static void loadLibraryOrganization(){
  g_favorites.clear();
  const int count=std::clamp(atoi(storeGet(g_global,"Library/FavoriteCount","0")),0,65536);
  for(int index=0;index<count;index++){
    const char *id=storeGet(g_global,("Library/Favorite"+std::to_string(index)).c_str(),"");
    if(*id) g_favorites.insert(id);
  }
  const char *start=storeGet(g_global,"Wrapper/StartPage","recent");
  g_libraryView=!strcmp(start,"all")?LibraryView::All:!strcmp(start,"favorites")?LibraryView::Favorites:LibraryView::Recent;
  g_libraryTabOpen={0,0,0};
  g_libraryTabOpen[(int)g_libraryView]=1;
}

static void saveLibraryOrganization(){
  storeRemovePrefix(g_global,"Library/Favorite");
  storeSet(g_global,"Library/FavoriteCount",std::to_string(g_favorites.size()).c_str());
  size_t index=0;
  for(const auto &id:g_favorites)
    storeSet(g_global,("Library/Favorite"+std::to_string(index++)).c_str(),id.c_str());
  storeSave(g_global,LAUNCHER_INI);
}

static void rebuildVisibleGames() {
  g_visibleGames.clear();
  for(Game &game:g_games){
    if(g_libraryView==LibraryView::Recent&&game.played<=0) continue;
    if(g_libraryView==LibraryView::Favorites&&!g_favorites.count(game.key)) continue;
    g_visibleGames.push_back(&game);
  }
  if(g_libraryView==LibraryView::Recent)
    std::stable_sort(g_visibleGames.begin(),g_visibleGames.end(),[](const Game *left,const Game *right){
      return left->played>right->played;
    });
}

static Game *visibleGame(int index) {
  return index>=0&&index<(int)g_visibleGames.size()?g_visibleGames[index]:nullptr;
}
// Where the cursor starts: on the game played last.
static int lastPlayedIndex(){
  int best=0;
  for(int index=1;index<(int)g_visibleGames.size();index++)
    if(g_visibleGames[index]->played>g_visibleGames[best]->played) best=index;
  return best;
}
static int visibleIndexForKey(const std::string &key)
{
  if(key.empty()) return 0;
  for(int index=0;index<(int)g_visibleGames.size();index++)
    if(g_visibleGames[index]->key==key) return index;
  return 0;
}

static int libraryTabCount(){ return 3; }

static int libraryTabIndex(){ return (int)g_libraryView; }

static void selectLibraryTab(int tab,int &selection){
  if(Game *game=visibleGame(selection)) g_librarySelections[libraryTabIndex()]=game->key;
  tab=std::clamp(tab,0,libraryTabCount()-1);
  g_libraryView=(LibraryView)tab;
  rebuildVisibleGames();
  selection=visibleIndexForKey(g_librarySelections[tab]);

  beginScreenFx();
}

static int detectRegion(const std::string &file) {
  std::string tags; int depth = 0;
  for (char c : file) {
    if (c=='('||c=='[') depth++;
    else if (c==')'||c==']') { if (depth) depth--; if (depth==0) tags += '|'; }
    else if (depth) tags += (char)tolower((unsigned char)c);
  }
  auto has = [&](const char *s){ return tags.find(s) != std::string::npos; };
  if (has("japan")||has("ntsc-j")||has("jpn")||has("(j)")) return 3;
  if (has("usa")||has("ntsc-u")||has("america")||has("(u)")) return 1;
  if (has("europe")||has("pal")||has("australia")||has("(uk")||has("france")||
      has("germany")||has("spain")||has("ital")||has("(e)")) return 2;
  std::string l; for (char c : file) l += (char)tolower((unsigned char)c);
  if (l.find("ntsc-j")!=std::string::npos) return 3;
  if (l.find("ntsc-u")!=std::string::npos) return 1;
  return 0;
}
static void applySort() {
  std::sort(g_games.begin(),g_games.end(),[](const Game &left,const Game &right){
    return strcasecmp(left.title.c_str(),right.title.c_str())<0;
  });
  rebuildVisibleGames();
}
static void recordPlayed(const Game &game){
  long long seq = atoll(storeGet(g_global,"Wrapper/PlaySeq","0")) + 1;
  char b[24]; snprintf(b,sizeof(b),"%lld",seq);
  storeSet(g_global,"Wrapper/PlaySeq",b);
  storeSet(g_recent,game.key.c_str(),b);
}

static bool hasGameExt(const char *n) {
  const char *e = strrchr(n, '.');
  if (!e) return false;
  static const char *x[] = { ".wua",".wud",".wux",".wuhb",".rpx",".elf",".iso" };
  for (auto s : x) if (!strcasecmp(e, s)) return true;
  return false;
}
static std::string join(const std::string &b, const std::string &n) { std::string r=b; if(!r.empty()&&r.back()=='/') r.pop_back(); return r+"/"+n; }
static std::string foldedKey(std::string key);
static bool pathAtOrBelow(const std::string &path,const std::string &root);
static bool isUsbStoragePath(const std::string &path);

static std::string normalizeLocationPath(const std::string &input) {
  std::string path=trim(input);
  if(path.empty()) return {};
  std::string output;
  output.reserve(path.size()+1);
  bool slash=false;
  for(char c:path){
    if(c=='\\') c='/';
    if(c=='/'){
      if(slash) continue;
      slash=true;
    } else slash=false;
    output+=c;
  }
  size_t colon=output.find(':');
  if(colon!=std::string::npos && colon+1==output.size()) output+='/';
  size_t minimum=colon==std::string::npos?1:colon+2;
  while(output.size()>minimum && output.back()=='/') output.pop_back();
  return output;
}

static std::string pathIdentity(const std::string &input) {
  return foldedKey(normalizeLocationPath(input));
}

static std::string usbStableIdForPath(const std::string &path,
                                     const std::vector<SwitchStorage::Location> &locations) {
  for(const auto &location:locations)
    if(pathAtOrBelow(path,location.path)) return location.id;
  return {};
}
static std::string usbStableIdForPath(const std::string &path) {
  return usbStableIdForPath(path,SwitchStorage::ListUsbLocations());
}

struct GameSourceRecord {
  std::string storedPath;
  std::string runtimePath;
  std::string stableId;
  std::string physicalId;
  std::string relative;
  bool relativeValid=true;
};

static bool normalizeUsbRelative(const std::string &input,std::string &output) {
  std::string value=input;
  std::replace(value.begin(),value.end(),'\\','/');
  output.clear();
  size_t offset=0;
  while(offset<=value.size()){
    size_t slash=value.find('/',offset);
    std::string component=value.substr(offset,slash==std::string::npos?std::string::npos:slash-offset);
    if(component=="..") return false;
    if(!component.empty()&&component!="."){
      if(!output.empty()) output+='/';
      output+=component;
    }
    if(slash==std::string::npos) break;
    offset=slash+1;
  }
  return true;
}

static std::string unresolvedUsbSource(const std::string &stableId,const std::string &relative) {
  return "usb-id:"+stableId+(relative.empty()?std::string{}:"/"+relative);
}

static bool isUnresolvedUsbSource(const std::string &path) {
  return path.rfind("usb-id:",0)==0;
}

static bool parseUnresolvedUsbSource(const std::string &path,std::string &stableId,
                                     std::string &relative) {
  static constexpr const char *PREFIX="usb-id:";
  if(path.rfind(PREFIX,0)!=0) return false;
  const size_t slash=path.find('/',strlen(PREFIX));
  stableId=path.substr(strlen(PREFIX),slash==std::string::npos?std::string::npos:slash-strlen(PREFIX));
  const std::string rawRelative=slash==std::string::npos?std::string{}:path.substr(slash+1);
  return !stableId.empty()&&normalizeUsbRelative(rawRelative,relative);
}

static bool directoryExists(const std::string &path) {
  struct stat info{};
  return stat(path.c_str(),&info)==0&&S_ISDIR(info.st_mode);
}

static std::string gameSourceIdentity(const GameSourceRecord &record) {
  if(!record.stableId.empty()) return "usb:"+foldedKey(record.stableId)+"/"+foldedKey(record.relative);
  return pathIdentity(record.runtimePath.empty()?record.storedPath:record.runtimePath);
}

static bool bindMountedUsbPath(const std::string &path,
                               const std::vector<SwitchStorage::Location> &locations,
                               std::string &stableId,std::string &physicalId,
                               std::string &relative) {
  const std::string normalizedPath=normalizeLocationPath(path);
  for(const auto &location:locations){
    const std::string root=normalizeLocationPath(location.path);
    if(!pathAtOrBelow(normalizedPath,root)) continue;
    std::string rawRelative=normalizedPath.substr(std::min(normalizedPath.size(),root.size()));
    while(!rawRelative.empty()&&rawRelative.front()=='/') rawRelative.erase(rawRelative.begin());
    if(!normalizeUsbRelative(rawRelative,relative)) return false;
    stableId=location.id;
    physicalId=location.physicalId;
    return true;
  }
  return false;
}

static std::vector<GameSourceRecord> loadSavedGameSourceRecords() {
  std::vector<GameSourceRecord> records;
  int count=std::max(0,std::min(16,atoi(storeGet(g_global,"Wrapper/GamePathCount","1"))));
  for(int i=0;i<count;i++){
    const std::string prefix="Wrapper/GamePath"+std::to_string(i);
    GameSourceRecord record;
    record.storedPath=normalizeLocationPath(storeGet(g_global,prefix.c_str(),i==0?DEF_GAMEDIR:""));
    record.runtimePath=record.storedPath;
    record.stableId=storeGet(g_global,("Wrapper/GamePathStable"+std::to_string(i)).c_str(),"");
    record.physicalId=storeGet(g_global,("Wrapper/GamePathPhysical"+std::to_string(i)).c_str(),"");
    const std::string rawRelative=storeGet(g_global,("Wrapper/GamePathRelative"+std::to_string(i)).c_str(),"");
    record.relativeValid=normalizeUsbRelative(rawRelative,record.relative);
    if(!record.storedPath.empty()||!record.stableId.empty()) records.push_back(std::move(record));
  }
  return records;
}

static std::mutex g_gameSourceCacheMutex;
static std::vector<GameSourceRecord> g_gameSourceCache;
static uint64_t g_gameSourceCacheGeneration=0;
static bool g_gameSourceCacheValid=false;

static void invalidateGameSourceCache() {
  std::lock_guard<std::mutex> lock(g_gameSourceCacheMutex);
  g_gameSourceCacheValid=false;
}

static void persistGameSourceRecords(const std::vector<GameSourceRecord> &input) {
  std::vector<GameSourceRecord> records;
  std::unordered_set<std::string> seen;
  for(const auto &entry:input){
    GameSourceRecord record=entry;
    if(record.storedPath.empty()&&!isUnresolvedUsbSource(record.runtimePath))
      record.storedPath=normalizeLocationPath(record.runtimePath);
    const std::string identity=gameSourceIdentity(record);
    if(identity.empty()||!seen.insert(identity).second||records.size()>=16) continue;
    records.push_back(std::move(record));
  }
  storeRemovePrefix(g_global,"Wrapper/GamePath");
  storeSet(g_global,"Wrapper/GamePathCount",std::to_string(records.size()).c_str());
  for(size_t index=0;index<records.size();index++){
    const std::string pathKey="Wrapper/GamePath"+std::to_string(index);
    storeSet(g_global,pathKey.c_str(),records[index].storedPath.c_str());
    if(!records[index].stableId.empty()){
      storeSet(g_global,("Wrapper/GamePathStable"+std::to_string(index)).c_str(),records[index].stableId.c_str());
      if(!records[index].physicalId.empty())
        storeSet(g_global,("Wrapper/GamePathPhysical"+std::to_string(index)).c_str(),records[index].physicalId.c_str());
      storeSet(g_global,("Wrapper/GamePathRelative"+std::to_string(index)).c_str(),records[index].relative.c_str());
    }
  }
  invalidateGameSourceCache();
}

static bool resolveStableGameSource(GameSourceRecord &record,
                                    const std::vector<SwitchStorage::Location> &locations,
                                    bool allowRebind,bool &persistChanged) {
  if(record.stableId.empty()) return false;
  if(!record.relativeValid){
    record.runtimePath=unresolvedUsbSource(record.stableId,{});
    return false;
  }
  const auto stable=std::find_if(locations.begin(),locations.end(),[&](const auto &location){
    return location.id==record.stableId;
  });
  if(stable!=locations.end()){
    const std::string root=normalizeLocationPath(stable->path);
    const std::string candidate=normalizeLocationPath(root+record.relative);
    if(pathAtOrBelow(candidate,root)){
      record.runtimePath=candidate;
      if(pathIdentity(record.storedPath)!=pathIdentity(candidate)){
        record.storedPath=candidate;
        persistChanged=true;
      }
      if(record.physicalId!=stable->physicalId){
        record.physicalId=stable->physicalId;
        persistChanged=true;
      }
      return true;
    }
    record.runtimePath=unresolvedUsbSource(record.stableId,record.relative);
    return false;
  }
  if(allowRebind){
    const SwitchStorage::Location *physicalMatch=nullptr;
    std::string physicalPath;
    if(!record.physicalId.empty()) for(const auto &location:locations){
      if(location.physicalId!=record.physicalId) continue;
      const std::string root=normalizeLocationPath(location.path);
      const std::string candidate=normalizeLocationPath(root+record.relative);
      if(!pathAtOrBelow(candidate,root)||!directoryExists(candidate)) continue;
      if(physicalMatch){ physicalMatch=nullptr; physicalPath.clear(); break; }
      physicalMatch=&location;
      physicalPath=candidate;
    }
    if(physicalMatch){
      record.stableId=physicalMatch->id;
      record.storedPath=physicalPath;
      record.runtimePath=physicalPath;
      persistChanged=true;
      return true;
    }
    const SwitchStorage::Location *match=nullptr;
    std::string matchedPath;
    for(const auto &location:locations){
      const std::string root=normalizeLocationPath(location.path);
      const std::string candidate=normalizeLocationPath(root+record.relative);
      if(!pathAtOrBelow(candidate,root)||!directoryExists(candidate)) continue;
      if(match){ match=nullptr; matchedPath.clear(); break; }
      match=&location;
      matchedPath=candidate;
    }
    if(match){
      record.stableId=match->id;
      record.physicalId=match->physicalId;
      record.storedPath=matchedPath;
      record.runtimePath=matchedPath;
      persistChanged=true;
      return true;
    }
  }
  record.runtimePath=unresolvedUsbSource(record.stableId,record.relative);
  return false;
}

static std::vector<GameSourceRecord> resolveGameSourceRecords(std::vector<GameSourceRecord> records,
    const std::vector<SwitchStorage::Location> &locations,bool allowRebind,bool *persistChangedOutput) {
  bool persistChanged=false;
  std::vector<GameSourceRecord> resolved;
  std::unordered_set<std::string> seen;
  for(auto &record:records){
    if(!record.stableId.empty()){
      resolveStableGameSource(record,locations,allowRebind,persistChanged);
    } else if(allowRebind&&isUsbStoragePath(record.storedPath)){
      std::string stableId,physicalId,relative;
      if(directoryExists(record.storedPath)&&
         bindMountedUsbPath(record.storedPath,locations,stableId,physicalId,relative)){
        record.stableId=std::move(stableId);
        record.physicalId=std::move(physicalId);
        record.relative=std::move(relative);
        record.relativeValid=true;
        record.runtimePath=record.storedPath;
        persistChanged=true;
      } else if(!directoryExists(record.storedPath)){
        const size_t colon=record.storedPath.find(':');
        const std::string rawRelative=colon==std::string::npos?std::string{}:record.storedPath.substr(colon+1);
        record.relativeValid=normalizeUsbRelative(rawRelative,record.relative);
        const SwitchStorage::Location *match=nullptr;
        std::string matchedPath;
        if(record.relativeValid) for(const auto &location:locations){
          const std::string root=normalizeLocationPath(location.path);
          const std::string candidate=normalizeLocationPath(root+record.relative);
          if(!pathAtOrBelow(candidate,root)||!directoryExists(candidate)) continue;
          if(match){ match=nullptr; matchedPath.clear(); break; }
          match=&location;
          matchedPath=candidate;
        }
        if(match){
          record.stableId=match->id;
          record.physicalId=match->physicalId;
          record.storedPath=matchedPath;
          record.runtimePath=matchedPath;
          persistChanged=true;
        }
      }
    }
    const std::string identity=gameSourceIdentity(record);
    if(identity.empty()||!seen.insert(identity).second){
      if(allowRebind) persistChanged=true;
      continue;
    }
    resolved.push_back(std::move(record));
  }
  if(persistChangedOutput) *persistChangedOutput=persistChanged;
  return resolved;
}

static void cacheGameSourceRecords(const std::vector<GameSourceRecord> &records,uint64_t generation) {
  std::lock_guard<std::mutex> lock(g_gameSourceCacheMutex);
  g_gameSourceCache=records;
  g_gameSourceCacheGeneration=generation;
  g_gameSourceCacheValid=true;
}

static std::vector<GameSourceRecord> resolvedGameSourceRecords(bool allowRebind,
                                                               bool *persistChangedOutput=nullptr) {
  const auto snapshot=SwitchStorage::GetUsbSnapshot();
  if(!allowRebind){
    std::lock_guard<std::mutex> lock(g_gameSourceCacheMutex);
    if(g_gameSourceCacheValid&&g_gameSourceCacheGeneration==snapshot.generation){
      if(persistChangedOutput) *persistChangedOutput=false;
      return g_gameSourceCache;
    }
  }
  auto records=resolveGameSourceRecords(loadSavedGameSourceRecords(),snapshot.locations,
                                       allowRebind,persistChangedOutput);
  cacheGameSourceRecords(records,snapshot.generation);
  return records;
}

static std::vector<std::string> loadGameSources() {
  std::vector<std::string> paths;
  for(auto &record:resolvedGameSourceRecords(false))
    if(!record.runtimePath.empty()) paths.push_back(std::move(record.runtimePath));
  return paths;
}

static void saveGameSources(const std::vector<std::string> &input) {
  const auto existing=resolvedGameSourceRecords(false);
  const auto locations=SwitchStorage::ListUsbLocations();
  std::vector<GameSourceRecord> records;
  std::unordered_set<std::string> seen;
  for(const auto &entry:input){
    GameSourceRecord record;
    record.runtimePath=normalizeLocationPath(entry);
    if(record.runtimePath.empty()) continue;
    if(parseUnresolvedUsbSource(record.runtimePath,record.stableId,record.relative)){
      const auto old=std::find_if(existing.begin(),existing.end(),[&](const auto &candidate){
        return candidate.stableId==record.stableId&&foldedKey(candidate.relative)==foldedKey(record.relative);
      });
      if(old!=existing.end()){
        record.storedPath=old->storedPath;
        record.physicalId=old->physicalId;
      }
    } else {
      record.storedPath=record.runtimePath;
      if(!directoryExists(record.runtimePath)||
         !bindMountedUsbPath(record.runtimePath,locations,record.stableId,record.physicalId,record.relative)){
        const auto old=std::find_if(existing.begin(),existing.end(),[&](const auto &candidate){
          return pathIdentity(candidate.runtimePath)==pathIdentity(record.runtimePath)||
                 pathIdentity(candidate.storedPath)==pathIdentity(record.runtimePath);
        });
        if(old!=existing.end()){
          record.stableId=old->stableId;
          record.physicalId=old->physicalId;
          record.relative=old->relative;
          record.relativeValid=old->relativeValid;
        }
      }
    }
    const std::string identity=gameSourceIdentity(record);
    if(identity.empty()||!seen.insert(identity).second||records.size()>=16) continue;
    records.push_back(std::move(record));
  }
  persistGameSourceRecords(records);
}

static std::vector<std::string> loadFavoriteFolders() {
  std::vector<std::string> paths;
  int count=std::max(0,std::min(24,atoi(storeGet(g_global,"Browser/FavoriteCount","0"))));
  std::unordered_set<std::string> seen;
  for(int i=0;i<count;i++){
    std::string key="Browser/Favorite"+std::to_string(i);
    std::string path=normalizeLocationPath(storeGet(g_global,key.c_str(),""));
    if(!path.empty() && seen.insert(pathIdentity(path)).second) paths.push_back(std::move(path));
  }
  return paths;
}

static void saveFavoriteFolders(const std::vector<std::string> &input) {
  std::vector<std::string> paths;
  std::unordered_set<std::string> seen;
  for(const auto &entry:input){
    std::string path=normalizeLocationPath(entry);
    if(!path.empty()&&seen.insert(pathIdentity(path)).second&&paths.size()<24) paths.push_back(std::move(path));
  }
  storeRemovePrefix(g_global,"Browser/Favorite");
  storeSet(g_global,"Browser/FavoriteCount",std::to_string(paths.size()).c_str());
  for(size_t i=0;i<paths.size();i++){
    std::string key="Browser/Favorite"+std::to_string(i);
    storeSet(g_global,key.c_str(),paths[i].c_str());
  }
  storeSave(g_global,LAUNCHER_INI);
}

static std::vector<SwitchStorage::SmbShare> loadSmbSharesFromStore() {
  std::vector<SwitchStorage::SmbShare> shares;
  std::unordered_set<std::string> ids;
  int count=std::max(0,std::min(8,atoi(storeGet(g_global,"Storage/SmbCount","0"))));
  for(int i=0;i<count;i++){
    std::string prefix="Storage/Smb"+std::to_string(i);
    SwitchStorage::SmbShare share;
    share.id=storeGet(g_global,(prefix+"Id").c_str(),"");
    share.name=storeGet(g_global,(prefix+"Name").c_str(),"");
    share.server=storeGet(g_global,(prefix+"Server").c_str(),"");
    share.share=storeGet(g_global,(prefix+"Share").c_str(),"");
    share.path=storeGet(g_global,(prefix+"Path").c_str(),"");
    share.user=storeGet(g_global,(prefix+"User").c_str(),"");
    share.password=storeGet(g_global,(prefix+"Password").c_str(),"");
    share.domain=storeGet(g_global,(prefix+"Domain").c_str(),"");
    const char *automatic=storeGet(g_global,(prefix+"AutoMount").c_str(),"true");
    share.autoMount=!strcmp(automatic,"true")||!strcmp(automatic,"1");
    if(!SwitchStorage::SmbRootPath(share.id).empty()&&!share.server.empty()&&!share.share.empty()&&ids.insert(share.id).second)
      shares.push_back(std::move(share));
  }
  return shares;
}

static void saveSmbShares(const std::vector<SwitchStorage::SmbShare> &shares) {
  storeRemovePrefix(g_global,"Storage/Smb");
  storeSet(g_global,"Storage/SmbCount",std::to_string(shares.size()).c_str());
  for(size_t i=0;i<shares.size();i++){
    const auto &share=shares[i]; std::string prefix="Storage/Smb"+std::to_string(i);
    storeSet(g_global,(prefix+"Id").c_str(),share.id.c_str());
    storeSet(g_global,(prefix+"Name").c_str(),share.name.c_str());
    storeSet(g_global,(prefix+"Server").c_str(),share.server.c_str());
    storeSet(g_global,(prefix+"Share").c_str(),share.share.c_str());
    storeSet(g_global,(prefix+"Path").c_str(),share.path.c_str());
    storeSet(g_global,(prefix+"User").c_str(),share.user.c_str());
    storeSet(g_global,(prefix+"Password").c_str(),share.password.c_str());
    storeSet(g_global,(prefix+"Domain").c_str(),share.domain.c_str());
    storeSet(g_global,(prefix+"AutoMount").c_str(),share.autoMount?"true":"false");
  }
  storeSave(g_global,LAUNCHER_INI);
}

static bool isJunkToken(const std::string &tok) {
  std::string l;
  for (char c : tok) l += (char)tolower((unsigned char)c);
  static const char *junk[] = {
    "pal","ntsc","ntsc-u","ntsc-j","ntscu","ntscj","usa","us","europe","eu","japan","jp","jpn",
    "world","korea","asia","multi","multi3","multi5","nkit","redump","proper","unl","disc","cd","dvd",
    "iso","chd","cso","zso","enfrespt",
  };
  for (auto j : junk) if (l == j) return true;
  if (l.size() >= 2 && l[0] == 'v' && isdigit((unsigned char)l[1])) return true;
  return false;
}
static std::string cleanTitle(const std::string &file) {
  std::string s = file;
  size_t dot = s.find_last_of('.');
  if (dot != std::string::npos) s = s.substr(0, dot);
  std::string o; int depth = 0;
  for (char c : s) {
    if (c == '(' || c == '[' || c == '{') depth++;
    else if (c == ')' || c == ']' || c == '}') { if (depth) depth--; }
    else if (!depth) o += (c == '_') ? ' ' : c;
  }
  std::string w; bool sp = true;
  for (char c : o) { if (isspace((unsigned char)c)) { if (!sp) w += ' '; sp = true; } else { w += c; sp = false; } }
  o = trim(w);
  std::string filtered;
  for(size_t start=0;start<o.size();){
    size_t end=o.find(' ',start);
    std::string token=o.substr(start,end==std::string::npos?std::string::npos:end-start);
    if(foldedKey(token)!="enfrespt"){
      if(!filtered.empty()) filtered+=' ';
      filtered+=token;
    }
    if(end==std::string::npos) break;
    start=end+1;
  }
  o=std::move(filtered);
  for (;;) {
    size_t p = o.find_last_of(" -");
    std::string last = (p == std::string::npos) ? o : o.substr(p + 1);
    if (!last.empty() && isJunkToken(last) && p != std::string::npos) {
      o = trim(o.substr(0, p));
      while (!o.empty() && (o.back() == '-' || o.back() == ' ' || o.back() == '.')) o.pop_back();
    } else break;
  }
  return trim(o);
}
static std::string sanitize(const std::string &file) {
  std::string s = file;
  size_t dot = s.find_last_of('.');
  if (dot != std::string::npos) s = s.substr(0, dot);
  std::string o;
  for (char c : s) o += (isalnum((unsigned char)c) || c=='-'||c=='_') ? c : '_';
  return o;
}

static std::string foldedKey(std::string key) {
  std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return key;
}

static std::string makeGameKey(const std::string &file, const std::string &path) {
  std::string base = sanitize(file);
  if (base.empty()) base = "game";
  if (base.size() > 80) base.resize(80);

  uint64_t hash = 1469598103934665603ULL;
  for (unsigned char c : cemu_normalizeTitlePath(path)) {
    hash ^= c;
    hash *= 1099511628211ULL;
  }
  char suffix[24];
  snprintf(suffix, sizeof(suffix), "-%016llx", (unsigned long long)hash);
  return base + suffix;
}

static uint64_t fingerprintGameFile(const std::string &path, const struct stat &st) {
  uint64_t hash=1469598103934665603ULL;
  auto feed=[&](const void *data,size_t size){
    const unsigned char *bytes=static_cast<const unsigned char*>(data);
    for(size_t i=0;i<size;i++){ hash^=bytes[i]; hash*=1099511628211ULL; }
  };
  const uint64_t size=static_cast<uint64_t>(st.st_size);
  feed(&size,sizeof(size));
  FILE *file=fopen(path.c_str(),"rb");
  if(!file) return hash;
  std::array<unsigned char,65536> buffer{};
  size_t read=fread(buffer.data(),1,buffer.size(),file);
  feed(buffer.data(),read);
  if(st.st_size>static_cast<off_t>(buffer.size()) &&
     fseeko(file,st.st_size-static_cast<off_t>(buffer.size()),SEEK_SET)==0){
    read=fread(buffer.data(),1,buffer.size(),file);
    feed(buffer.data(),read);
  }
  fclose(file);
  return hash;
}

static uint64_t fingerprintGameDirectory(const std::string &path,uint64_t titleId) {
  uint64_t hash=1469598103934665603ULL;
  auto feed=[&](const void *data,size_t size){
    const auto *bytes=static_cast<const unsigned char*>(data);
    for(size_t index=0;index<size;index++){hash^=bytes[index];hash*=1099511628211ULL;}
  };
  // Title metadata identifies an unpacked game independently of its folder
  // name. Sample the RPX header as a fallback for malformed/no-ID homebrew.
  feed(&titleId,sizeof(titleId));
  const std::string codePath=join(path,"code");
  DIR *directory=opendir(codePath.c_str());
  if(directory){
    std::vector<std::string> candidates;dirent *entry=nullptr;
    while((entry=readdir(directory))){
      const std::string name=entry->d_name;
      const size_t dot=name.find_last_of('.');
      if(dot!=std::string::npos&&foldedKey(name.substr(dot))==".rpx")candidates.push_back(name);
    }
    closedir(directory);std::sort(candidates.begin(),candidates.end());
    if(!candidates.empty()){
      const std::string file=join(codePath,candidates.front());struct stat info{};
      if(stat(file.c_str(),&info)==0&&S_ISREG(info.st_mode)){
        const uint64_t size=(uint64_t)info.st_size;feed(&size,sizeof(size));
        FILE *input=fopen(file.c_str(),"rb");if(input){std::array<unsigned char,65536> bytes{};const size_t count=fread(bytes.data(),1,bytes.size(),input);feed(bytes.data(),count);fclose(input);}
      }
    }
  }
  return hash;
}

static std::string stableGameKey(uint64_t titleId,const std::string &path,const struct stat &st,
                                 bool isDirectory,uint64_t knownFingerprint=0) {
  char key[64]{};
  if(titleId&&isDirectory){
    snprintf(key,sizeof(key),"wiiu-dir-%016llx",(unsigned long long)titleId);
    return key;
  }
  uint64_t fingerprint=knownFingerprint;
  if(!fingerprint&&!isDirectory) fingerprint=fingerprintGameFile(path,st);
  else if(isDirectory) fingerprint=fingerprintGameDirectory(path,titleId);
  if(titleId) snprintf(key,sizeof(key),"wiiu-%016llx-%016llx",(unsigned long long)titleId,
                       (unsigned long long)fingerprint);
  else snprintf(key,sizeof(key),"content-%016llx",(unsigned long long)fingerprint);
  return key;
}

struct GameIdentityRecord {
  std::string key,format,canonicalPath,currentPath;
  std::vector<std::string> previousPaths;
  uint64_t titleId=0,fingerprint=0;
  bool retired=false;
};

static constexpr size_t MAX_PREVIOUS_LIBRARY_PATHS=6;

static std::string identityFormat(const std::string &path,bool directory) {
  if(directory) return "dir";
  const size_t dot=path.find_last_of('.');
  return foldedKey(dot==std::string::npos?std::string{}:path.substr(dot+1));
}

static std::string identityScope(const std::string &canonical) {
  if(canonical.rfind("usb:",0)==0||canonical.rfind("smb:",0)==0){
    const size_t slash=canonical.find('/',4);
    return slash==std::string::npos?canonical:canonical.substr(0,slash);
  }
  const size_t colon=canonical.find(':');
  return colon==std::string::npos?std::string{}:canonical.substr(0,colon+1);
}

static std::string canonicalGamePath(const std::string &input) {
  const std::string path=normalizeLocationPath(input);
  for(const auto &location:SwitchStorage::ListUsbLocations()){
    const std::string root=normalizeLocationPath(location.path);
    if(!pathAtOrBelow(path,root)) continue;
    std::string relative=path.substr(std::min(path.size(),root.size()));
    while(!relative.empty()&&relative.front()=='/') relative.erase(relative.begin());
    return "usb:"+foldedKey(location.id)+"/"+foldedKey(relative);
  }
  // SMB devoptab names are deterministically derived from the configured
  // share ID, so the normalized path is already independent of server aliases.
  return pathIdentity(path);
}

static bool identityPathExists(const GameIdentityRecord &record) {
  if(record.retired||record.currentPath.empty())return false;
  struct stat info{};
  if(stat(record.currentPath.c_str(),&info)!=0||(!S_ISREG(info.st_mode)&&!S_ISDIR(info.st_mode)))return false;
  // A recycled umsN: alias must never make an old record look live for a
  // different disk.  Re-resolve the stable USB identity before reserving it.
  return canonicalGamePath(record.currentPath)==record.canonicalPath;
}

static size_t canonicalRenameScore(const std::string &left,const std::string &right) {
  const size_t leftSlash=left.find_last_of('/'),rightSlash=right.find_last_of('/');
  if(leftSlash!=std::string::npos&&rightSlash!=std::string::npos&&
     left.substr(0,leftSlash)==right.substr(0,rightSlash))
    return (size_t{1}<<30)+leftSlash;
  size_t common=0,lastBoundary=0;
  while(common<left.size()&&common<right.size()&&left[common]==right[common]){
    if(left[common]=='/')lastBoundary=common+1;
    ++common;
  }
  return lastBoundary;
}

static void rememberPreviousPath(GameIdentityRecord &record,const std::string &path) {
  const std::string normalized=normalizeLocationPath(path);
  if(normalized.empty()) return;
  record.previousPaths.erase(std::remove_if(record.previousPaths.begin(),record.previousPaths.end(),
    [&](const std::string &entry){return pathIdentity(entry)==pathIdentity(normalized);}),record.previousPaths.end());
  record.previousPaths.push_back(normalized);
  if(record.previousPaths.size()>MAX_PREVIOUS_LIBRARY_PATHS)
    record.previousPaths.erase(record.previousPaths.begin(),
                               record.previousPaths.end()-MAX_PREVIOUS_LIBRARY_PATHS);
}

static std::string encodeIdentityField(const std::string &value) {
  static const char hex[]="0123456789ABCDEF";
  std::string encoded;encoded.reserve(value.size()*2);
  for(unsigned char byte:value){encoded.push_back(hex[byte>>4]);encoded.push_back(hex[byte&15]);}
  return encoded;
}

static bool decodeIdentityField(const std::string &value,std::string &decoded) {
  if(value.size()%2) return false;
  auto digit=[](unsigned char c)->int{
    if(c>='0'&&c<='9')return c-'0';
    c=(unsigned char)std::tolower(c);return c>='a'&&c<='f'?c-'a'+10:-1;
  };
  decoded.clear();decoded.reserve(value.size()/2);
  for(size_t index=0;index<value.size();index+=2){
    const int high=digit(value[index]),low=digit(value[index+1]);
    if(high<0||low<0){decoded.clear();return false;}
    decoded.push_back((char)((high<<4)|low));
  }
  return true;
}

static bool parseIdentityRecord(const KV &entry,GameIdentityRecord &record) {
  record={};record.key=entry.k;
  if(entry.v.rfind("v2,",0)==0){
    std::vector<std::string> fields;size_t start=3;
    for(;;){const size_t comma=entry.v.find(',',start);fields.push_back(entry.v.substr(start,comma==std::string::npos?std::string::npos:comma-start));if(comma==std::string::npos)break;start=comma+1;}
    if(fields.size()<7)return false;
    char *end=nullptr;errno=0;record.titleId=strtoull(fields[0].c_str(),&end,16);if(errno||!end||*end)return false;
    record.format=fields[1];errno=0;record.fingerprint=strtoull(fields[2].c_str(),&end,16);if(errno||!end||*end)return false;
    if(!decodeIdentityField(fields[3],record.canonicalPath)||!decodeIdentityField(fields[4],record.currentPath))return false;
    record.retired=fields[5]=="1";errno=0;const unsigned long count=strtoul(fields[6].c_str(),&end,10);if(errno||!end||*end||count>MAX_PREVIOUS_LIBRARY_PATHS||fields.size()!=7+count)return false;
    for(size_t index=0;index<count;index++){std::string path;if(!decodeIdentityField(fields[7+index],path))return false;record.previousPaths.push_back(std::move(path));}
    return !record.key.empty()&&!record.format.empty()&&!record.canonicalPath.empty();
  }
  // Read the 1.0.x hash-only format so existing per-game data keeps its ID.
  // It is upgraded to v2 as soon as a compatible title is observed.
  char format[20]{};unsigned long long title=0,fingerprint=0,scope=0,locator=0;int used=0;
  if(sscanf(entry.v.c_str(),"%llx,%19[^,],%llx,%llx,%llx%n",&title,format,&fingerprint,&scope,&locator,&used)!=5||entry.v[used])return false;
  record.format=format;record.titleId=(uint64_t)title;record.fingerprint=(uint64_t)fingerprint;
  return !record.key.empty();
}

static void saveIdentityRecord(Store &store,const GameIdentityRecord &record) {
  char header[128];snprintf(header,sizeof(header),"v2,%016llx,%s,%016llx,",
    (unsigned long long)record.titleId,record.format.c_str(),(unsigned long long)record.fingerprint);
  std::string value=header+encodeIdentityField(record.canonicalPath)+","+
    encodeIdentityField(record.currentPath)+","+(record.retired?"1":"0")+","+
    std::to_string(record.previousPaths.size());
  for(const std::string &path:record.previousPaths)value+=","+encodeIdentityField(path);
  storeSet(store,record.key.c_str(),value.c_str());
}

static std::string choosePersistentGameKey(const Store &registry,Store &refreshed,
                                           std::unordered_set<std::string> &used,
                                           std::unordered_set<std::string> &reservedIds,
                                           const std::unordered_set<std::string> &reservedCanonicalPaths,
                                           uint64_t titleId,uint64_t fingerprint,
                                           const std::string &format,const std::string &canonical,
                                           const std::string &currentPath) {
  std::vector<GameIdentityRecord> records;
  for(const KV &entry:registry.kv){ GameIdentityRecord record; if(parseIdentityRecord(entry,record)) records.push_back(std::move(record)); }
  auto compatible=[&](const GameIdentityRecord &record){
    return record.format==format&&record.titleId==titleId;
  };
  GameIdentityRecord *chosen=nullptr;
  for(auto &record:records)if(!record.retired&&!used.count(record.key)&&
    record.canonicalPath==canonical&&compatible(record)){chosen=&record;break;}
  for(auto &record:records)if(!record.retired&&record.canonicalPath==canonical&&!compatible(record)){
    rememberPreviousPath(record,record.currentPath);record.currentPath.clear();record.retired=true;saveIdentityRecord(refreshed,record);
    reservedIds.erase(record.key);
  }
  const std::string scope=identityScope(canonical);
  if(!chosen){
    GameIdentityRecord *best=nullptr;size_t bestScore=0;bool tied=false;
    for(auto &record:records){
      if(record.retired||used.count(record.key)||!compatible(record)||record.fingerprint!=fingerprint||
         scope.empty()||identityScope(record.canonicalPath)!=scope)continue;
      if(reservedIds.count(record.key)&&!record.canonicalPath.empty()&&
         reservedCanonicalPaths.count(record.canonicalPath))continue;
      const size_t score=canonicalRenameScore(record.canonicalPath,canonical);
      if(!best||score>bestScore){best=&record;bestScore=score;tied=false;}
      else if(score==bestScore)tied=true;
    }
    // If two vanished identical copies are indistinguishable, keep both old
    // records reserved rather than silently attaching the wrong settings.
    if(best&&!tied){chosen=best;reservedIds.erase(best->key);}
  }
  // Legacy hash-only records have no locator. Match only an unambiguous
  // compatible record, preserving its historical key without guessing between
  // identical copies.
  if(!chosen){
    std::vector<GameIdentityRecord*> legacy;
    for(auto &record:records)if(!record.retired&&!used.count(record.key)&&record.canonicalPath.empty()&&
      compatible(record)&&(record.fingerprint==fingerprint||(format=="dir"&&titleId!=0)))legacy.push_back(&record);
    if(legacy.size()==1)chosen=legacy.front();
  }
  GameIdentityRecord current;
  if(chosen) current=*chosen;
  else {
    struct stat dummy{}; dummy.st_size=0;
    current.key=stableGameKey(titleId,"",dummy,false,fingerprint);
    const std::string base=current.key;
    auto registryHas=[&](const std::string &key){
      return std::any_of(registry.kv.begin(),registry.kv.end(),[&](const KV &entry){return entry.k==key;});
    };
    for(unsigned suffix=2;used.count(current.key)||registryHas(current.key);suffix++)
      current.key=base+"-"+std::to_string(suffix);
  }
  const std::string normalized=normalizeLocationPath(currentPath);
  if(!current.currentPath.empty()&&pathIdentity(current.currentPath)!=pathIdentity(normalized))
    rememberPreviousPath(current,current.currentPath);
  current.titleId=titleId;current.fingerprint=fingerprint;current.format=format;
  current.canonicalPath=canonical;current.currentPath=normalized;current.retired=false;
  used.insert(current.key); saveIdentityRecord(refreshed,current);
  reservedIds.erase(current.key);
  return current.key;
}

static void migrateIdentityFile(const std::string &directory,const std::string &oldKey,
                                const std::string &newKey,const char *extension) {
  if(oldKey.empty()||oldKey==newKey) return;
  const std::string oldPath=directory+"/"+oldKey+extension;
  const std::string newPath=directory+"/"+newKey+extension;
  struct stat oldStat{},newStat{};
  if(stat(oldPath.c_str(),&oldStat)!=0||stat(newPath.c_str(),&newStat)==0) return;
  (void)rename(oldPath.c_str(),newPath.c_str());
}

static void migrateGameIdentity(Game &game) {
  if(game.legacyKey.empty()||game.legacyKey==game.key) return;
  if(!storeGet(g_titles,game.key.c_str(),"")[0]){
    const char *legacy=storeGet(g_titles,game.legacyKey.c_str(),"");
    if(legacy[0]) storeSet(g_titles,game.key.c_str(),legacy);
  }
  if(!storeGet(g_recent,game.key.c_str(),"")[0]){
    const char *legacy=storeGet(g_recent,game.legacyKey.c_str(),"");
    if(legacy[0]) storeSet(g_recent,game.key.c_str(),legacy);
  }
  migrateIdentityFile(COVERS_DIR,game.legacyKey,game.key,".png");
  migrateIdentityFile(COVERS_DIR,game.legacyKey,game.key,".background.png");
  migrateIdentityFile(GAMECFG_DIR,game.legacyKey,game.key,".ini");
}


static bool gameFileExists(const char *dir, const Game &game, const char *extension) {
  return regularFileExists(std::string(dir) + "/" + game.key + extension);
}

static std::string fileNameOf(const std::string &path);

static bool nameIsBareTitleId(const std::string &name) {
  if(name.size()!=16) return false;
  for(unsigned char c:name) if(!isxdigit(c)) return false;
  return true;
}

static bool directoryIsTitle(const std::string &path) {
  struct stat info{};
  if(stat((path+"/code").c_str(),&info)==0) return true;
  const uint64_t nusTitleId=cemu_readNusTitleId(path);
  return nusTitleId!=0&&(uint32_t)(nusTitleId>>32)==0x00050000;
}

struct LibraryScanState {
  std::mutex mutex;
  std::deque<Game> ready;
  Store refreshedContainerTitles;
  Store refreshedIdentities;
  Store publishedIdentities;
  std::vector<std::string> completedSources;
  std::unordered_set<std::string> foundPaths;
  std::atomic<bool> cancel{false};
  std::atomic<bool> done{false};
  bool replace=true;
  bool cleared=false;
  size_t unsortedPublished=0;
  std::thread worker;
};
static std::shared_ptr<LibraryScanState> g_libraryScan;
static bool g_libraryStoragePending=false;
static bool g_libraryEmptyShown=false;

static void wakeUiFromWorker(int code) {
  if(!g_sdlReady) return;
  SDL_Event event{}; event.type=SDL_USEREVENT; event.user.code=code; SDL_PushEvent(&event);
}
static void usbStatusWake(void*) { wakeUiFromWorker(0x55534248); }

#if defined(__SWITCH2__)
// --- Joy-Con mouse (Switch 2): the merged Nmouse pointer drives a cursor; a click is sent as an SDL finger.
static constexpr SDL_FingerID JOYCON_MOUSE_FINGER=0x4A434D53;
static constexpr Uint32 JOYCON_MOUSE_SHOWN_MS=4000;
static std::atomic_int g_mouseX{-1},g_mouseY{-1};
static std::atomic<Uint32> g_mouseMovedAt{0};
static std::atomic_bool g_mouseDown{false},g_mouseStop{false};
static std::thread g_mouseThread;

static bool joyConMouseInUse(){
  const Uint32 movedAt=g_mouseMovedAt.load(std::memory_order_relaxed);
  return g_mouseDown.load(std::memory_order_relaxed)||(movedAt&&SDL_GetTicks()-movedAt<JOYCON_MOUSE_SHOWN_MS);
}

static void pushJoyConMouseFinger(Uint32 type,int x,int y){
  SDL_Event event{};
  event.type=type;
  event.tfinger.timestamp=SDL_GetTicks();
  event.tfinger.touchId=JOYCON_MOUSE_FINGER;
  event.tfinger.fingerId=JOYCON_MOUSE_FINGER;
  event.tfinger.x=std::clamp((float)x/std::max(1,SW),0.f,1.f);
  event.tfinger.y=std::clamp((float)y/std::max(1,SH),0.f,1.f);
  event.tfinger.pressure=type==SDL_FINGERUP?0.f:1.f;
  SDL_PushEvent(&event);
}

static void joyConMouseThread(){
  if(R_FAILED(hidInitializeNmouse(nullptr,0,std::max(1,SW),std::max(1,SH),HidNmousePointerType_Default))) return;
  hidSetMergedNmouseSourceTypes(HidNmouseType_JoyLeft|HidNmouseType_JoyRight|HidNmouseType_StandardMouse);
  const int width=std::max(1,SW),height=std::max(1,SH);
  int lastX=-1,lastY=-1;
  u64 lastSample=0;
  Uint32 lastWake=0;
  bool hideWakeSent=true;
  while(!g_mouseStop.load(std::memory_order_acquire)){
    HidNmouseHandle handle{};
    HidNmouseState state{};
    size_t total=0;
    const bool present=R_SUCCEEDED(hidGetMergedNmouseHandle(&handle))&&
                       R_SUCCEEDED(hidGetNmouseStates(handle,&state,1,&total))&&total;
    if(present&&state.sampling_number!=lastSample){
      lastSample=state.sampling_number;
      const int x=std::clamp((int)state.x,0,width-1),y=std::clamp((int)state.y,0,height-1);
      const bool moved=lastX>=0&&(x!=lastX||y!=lastY);
      const bool held=(state.buttons&HidMouseButton_Left)!=0;
      const bool wasDown=g_mouseDown.load(std::memory_order_relaxed);
      const Uint32 now=SDL_GetTicks();
      if(moved){
        g_mouseMovedAt.store(now?now:1,std::memory_order_relaxed);
        hideWakeSent=false;
      }
      g_mouseX.store(x,std::memory_order_relaxed);
      g_mouseY.store(y,std::memory_order_relaxed);
      // A click counts only while the cursor shows, so a Joy-Con in hand keeps its shoulder buttons.
      if(held&&!wasDown&&joyConMouseInUse()){
        g_mouseDown.store(true,std::memory_order_relaxed);
        pushJoyConMouseFinger(SDL_FINGERDOWN,x,y);
      } else if(!held&&wasDown){
        g_mouseDown.store(false,std::memory_order_relaxed);
        pushJoyConMouseFinger(SDL_FINGERUP,x,y);
      } else if(wasDown&&moved){
        pushJoyConMouseFinger(SDL_FINGERMOTION,x,y);
      }
      // A static screen sleeps until an SDL event: wake it to draw the cursor where it went.
      if(moved&&now-lastWake>=16){
        wakeUiFromWorker(0x4D4F5553);
        lastWake=now;
      }
      lastX=x;lastY=y;
    }
    // Wake once more when the cursor times out, so a static screen erases it.
    if(!hideWakeSent&&!joyConMouseInUse()){
      wakeUiFromWorker(0x4D4F5553);
      hideWakeSent=true;
    }
    svcSleepThread(present?4000000ULL:50000000ULL);
  }
  hidFinalizeNmouse();
}

// While the cursor is in use, L/R/ZL/ZR only click.
static int SDLCALL joyConMouseEventFilter(void*,SDL_Event *event){
  if(!joyConMouseInUse()) return 1;
  if((event->type==SDL_CONTROLLERBUTTONDOWN||event->type==SDL_CONTROLLERBUTTONUP)&&
     (event->cbutton.button==SDL_CONTROLLER_BUTTON_LEFTSHOULDER||event->cbutton.button==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER))
    return 0;
  if(event->type==SDL_CONTROLLERAXISMOTION&&
     (event->caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERLEFT||event->caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERRIGHT))
    return 0;
  return 1;
}

static void startJoyConMouse(){
  // Once: SDL_SetEventFilter drops the queued events, and the filter passes everything while the mouse is off.
  static bool filterSet=false;
  if(!filterSet){
    SDL_SetEventFilter(joyConMouseEventFilter,nullptr);
    filterSet=true;
  }
  g_mouseStop.store(false,std::memory_order_release);
  g_mouseThread=std::thread(joyConMouseThread);
}

// Before a chainload or exit: the next program opens the Joy-Con mouse itself.
static void stopJoyConMouse(){
  if(!g_mouseThread.joinable()) return;
  g_mouseStop.store(true,std::memory_order_release);
  g_mouseThread.join();
  g_mouseDown.store(false,std::memory_order_relaxed);
  g_mouseMovedAt.store(0,std::memory_order_relaxed);
  g_mouseX.store(-1,std::memory_order_relaxed);
}

// The Launcher settings' "Joy-Con mouse" option (on by default).
static void applyJoyConMouseSetting(){
  const bool enabled=strcmp(storeGet(g_global,"Wrapper/JoyConMouse","true"),"false")!=0;
  if(enabled&&!g_mouseThread.joinable()) startJoyConMouse();
  else if(!enabled) stopJoyConMouse();
}

static void drawJoyConMouseCursor(){
  const int x=g_mouseX.load(std::memory_order_relaxed),y=g_mouseY.load(std::memory_order_relaxed);
  if(!g_ren||x<0||!joyConMouseInUse()) return;
  SDL_RenderSetClipRect(g_ren,nullptr);
  const float fx=(float)x,fy=(float)y;
  const SDL_Color edge={20,24,32,235},fill={250,252,255,255};
  const SDL_Vertex outline[]={{{fx-1.5f,fy-2.5f},edge,{0,0}},{{fx-1.5f,fy+21.f},edge,{0,0}},{{fx+16.f,fy+15.5f},edge,{0,0}}};
  const SDL_Vertex arrow[]={{{fx,fy},fill,{0,0}},{{fx,fy+17.f},fill,{0,0}},{{fx+12.5f,fy+13.f},fill,{0,0}}};
  SDL_RenderGeometry(g_ren,nullptr,outline,3,nullptr,0);
  SDL_RenderGeometry(g_ren,nullptr,arrow,3,nullptr,0);
}
#endif

static void libraryScanWorker(const std::shared_ptr<LibraryScanState> &state,
                              std::vector<std::string> sources,Store titles,Store recent,
                              Store containerTitles,Store identities) {
  auto titleCache=cemu_loadTitleCache(std::string(DATA_DIR)+"/title_list_cache.xml");
  std::unordered_set<std::string> seenPaths;
  std::unordered_set<std::string> usedIdentities;
  std::unordered_set<std::string> reservedIds;
  std::unordered_set<std::string> reservedCanonicalPaths;
  state->refreshedIdentities=identities; // Offline/unmounted scopes remain reserved.
  for(const KV &entry:identities.kv){
    GameIdentityRecord record;
    if(!parseIdentityRecord(entry,record)||record.retired)continue;
    reservedIds.insert(record.key);
    if(!record.canonicalPath.empty())
      reservedCanonicalPaths.insert(record.canonicalPath);
  }
  auto publish=[&](Game game){
    if(state->cancel.load()) return;
    bool wake=false;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      const char *identity=storeGet(state->refreshedIdentities,game.key.c_str(),"");
      if(identity[0]) storeSet(state->publishedIdentities,game.key.c_str(),identity);
      state->ready.emplace_back(std::move(game));
      wake=state->ready.size()==1||state->ready.size()%8==0;
    }
    if(wake) wakeUiFromWorker(0x5343414e);
  };
  for(const std::string &source:sources){
    if(state->cancel.load()) break;
    if(isUnresolvedUsbSource(source)) continue;
    const std::string sourceStorageId=usbStableIdForPath(source);
    DIR *directory=opendir(source.c_str());
    if(!directory) continue;
    std::vector<std::string> names;
    struct dirent *entry=nullptr;
    while(!state->cancel.load()&&(entry=readdir(directory))) if(entry->d_name[0]!='.') names.emplace_back(entry->d_name);
    closedir(directory);
    state->completedSources.push_back(normalizeLocationPath(source));
    // display name, path
    std::vector<std::pair<std::string,std::string>> candidates;
    if(directoryIsTitle(source)) candidates.emplace_back(fileNameOf(source),source);
    for(const std::string &name:names) candidates.emplace_back(name,join(source,name));
    const std::string canonicalRoot=pathIdentity(canonicalGamePath(source));
    std::unordered_set<std::string> listedPaths;
    for(const auto &candidate:candidates) listedPaths.insert(canonicalGamePath(candidate.second));
    // A completed directory listing proves which old names disappeared without
    // probing saved ums aliases while their devices are still mounting.
    for(const KV &entry:identities.kv){
      GameIdentityRecord record;
      if(!parseIdentityRecord(entry,record)||record.retired) continue;
      const size_t slash=record.canonicalPath.find_last_of('/');
      if(slash!=std::string::npos&&record.canonicalPath.substr(0,slash)==canonicalRoot&&
         !listedPaths.count(record.canonicalPath)) reservedCanonicalPaths.erase(record.canonicalPath);
    }
    for(const auto &candidate:candidates){
      if(state->cancel.load()) break;
      const std::string &name=candidate.first;
      const std::string &full=candidate.second;
      struct stat info{};
      const bool exists=SwitchStorage::GetCachedSmbStat(full,&info)||stat(full.c_str(),&info)==0;
      const bool isDirectory=exists&&S_ISDIR(info.st_mode);
      const bool isGameDirectory=isDirectory&&directoryIsTitle(full);
      if(!isGameDirectory&&(isDirectory||!hasGameExt(name.c_str()))) continue;
      if(!seenPaths.insert(pathIdentity(full)).second) continue;
      Game game;
      game.file=name;game.path=full;game.storageId=sourceStorageId;
      game.legacyKey=makeGameKey(game.file,full); game.key=game.legacyKey;
      if(exists){ game.added=(long long)info.st_mtime; game.modified=game.added; game.fileSize=(long long)info.st_size; }
      if(!isDirectory&&exists){
        const char *cached=storeGet(containerTitles,game.legacyKey.c_str(),"");
        long long size=0,mtime=0; unsigned long long id=0,fingerprint=0; int consumed=0;
        const int parsed=sscanf(cached,"%lld,%lld,%llx,%llx%n",&size,&mtime,&id,&fingerprint,&consumed);
        if(parsed>=3&&cached[consumed]==0&&size==(long long)info.st_size&&mtime==(long long)info.st_mtime&&(id>>48)==0x0005){
          game.titleId=(uint64_t)id;
          if(parsed==4) game.fingerprint=(uint64_t)fingerprint;
        }
      }
      if(!game.titleId) game.titleId=cemu_resolveBaseTitleId(full,titleCache,&game.titleIdError);
      if(!isDirectory&&!game.fingerprint) game.fingerprint=fingerprintGameFile(full,info);
      if(isDirectory&&!game.fingerprint) game.fingerprint=fingerprintGameDirectory(full,game.titleId);
      const std::string canonical=canonicalGamePath(full);
      game.key=choosePersistentGameKey(state->refreshedIdentities,state->refreshedIdentities,usedIdentities,
                                        reservedIds,reservedCanonicalPaths,
                                        game.titleId,game.fingerprint,
                                        identityFormat(full,isDirectory),canonical,full);
      state->foundPaths.insert(pathIdentity(full));
      const char *custom=storeGet(titles,game.key.c_str(),"");
      if(!custom[0]) custom=storeGet(titles,game.legacyKey.c_str(),"");
      game.title=custom[0]?custom:cleanTitle(game.file);
      if(!custom[0]&&nameIsBareTitleId(game.file)){
        std::string cached=cemu_titleNameFromCache(titleCache,game.titleId);
        if(!cached.empty()) game.title=std::move(cached);
      }
      game.region=detectRegion(game.file);
      const char *played=storeGet(recent,game.key.c_str(),"");
      if(!played[0]) played=storeGet(recent,game.legacyKey.c_str(),"0");
      game.played=atoll(played);
      game.hasCfg=gameFileExists(GAMECFG_DIR,game,".ini") ||
                  regularFileExists(std::string(GAMECFG_DIR)+"/"+game.legacyKey+".ini");
      if(!isDirectory&&exists&&game.titleId){
        char cached[128]; snprintf(cached,sizeof(cached),"%lld,%lld,%016llx,%016llx",game.fileSize,game.modified,
                                  (unsigned long long)game.titleId,(unsigned long long)game.fingerprint);
        storeSet(state->refreshedContainerTitles,game.key.c_str(),cached);
        storeSet(state->refreshedContainerTitles,game.legacyKey.c_str(),cached);
      }
      publish(std::move(game));
    }
  }
  if(!state->cancel.load()) for(auto &title:cemu_scanMlcTitles(std::string(DATA_DIR)+"/mlc01")){
    if(state->cancel.load()) break;
    Game game; game.titleId=title.titleId; game.iconPath=title.iconPath;
    char id[40]; snprintf(id,sizeof(id),"wiiu-installed-%016llx",(unsigned long long)title.titleId);
    game.key=id; game.file=id;
    const char *custom=storeGet(titles,game.key.c_str(),"");
    game.title=custom[0]?custom:(title.name.empty()?game.key:title.name);
    game.played=atoll(storeGet(recent,game.key.c_str(),"0"));
    struct stat profile{};
    game.hasCfg=stat((std::string(GAMEPROFILES_DIR)+"/"+game.key+".ini").c_str(),&profile)==0;
    publish(std::move(game));
  }
  state->done=true;
  wakeUiFromWorker(0x5343414e);
}

static void stopGameScan() {
  const auto state=g_libraryScan;
  if(!state) return;
  state->cancel=true;
  if(state->worker.joinable()) state->worker.join();
  g_libraryScan.reset();
}

static void startGameScan(std::vector<std::string> sources,bool replace=true) {
  stopGameScan();
  if(replace)cancelQueuedCoverDecodes();
  // Publish the SD/local first page before slower removable/network roots.
  // stable_sort preserves the user's ordering within each storage class.
  std::stable_sort(sources.begin(),sources.end(),[](const std::string &left,const std::string &right){
    auto rank=[](const std::string &path){
      if(path.rfind("cemusmb_",0)==0) return 2;
      if(path.size()>=5&&path[0]=='u'&&path[1]=='m'&&path[2]=='s'&&
         isdigit((unsigned char)path[3])&&path[4]==':') return 1;
      return 0;
    };
    return rank(left)<rank(right);
  });
  auto state=std::make_shared<LibraryScanState>();
  state->replace=replace;
  state->worker=std::thread(libraryScanWorker,state,std::move(sources),g_titles,g_recent,
                            g_containerTitles,g_gameIdentities);
  g_libraryScan=std::move(state);
}

static bool pumpGameScan() {
  const auto state=g_libraryScan;
  if(!state) return false;
  std::vector<Game> batch;
  Store publishedIdentities;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    // Stable-identity migration and file checks still happen on the SDL
    // thread. Keep that work bounded so input/rendering never waits on a
    // large ready batch.
    const size_t count=std::min(size_t{2},state->ready.size());
    batch.reserve(count);
    for(size_t i=0;i<count;i++){
      batch.emplace_back(std::move(state->ready.front()));
      state->ready.pop_front();
    }
    publishedIdentities.kv.swap(state->publishedIdentities.kv);
  }
  if(!publishedIdentities.kv.empty()){
    // Persist identities at the same time games become visible. A user can
    // immediately launch or forward a progressive result, so cancellation or
    // teardown must not discard the key that was already exposed.
    for(const KV &entry:publishedIdentities.kv)
      storeSet(g_gameIdentities,entry.k.c_str(),entry.v.c_str());
    storeSave(g_gameIdentities,GAME_IDENTITIES_INI);
  }
  if(!batch.empty()&&state->replace&&!state->cleared){
    for(Game &game:g_games) releaseGameArtwork(game);
    g_games.clear(); state->cleared=true;
  }
  for(Game &game:batch){
    migrateGameIdentity(game);
    auto existing=std::find_if(g_games.begin(),g_games.end(),[&](const Game &candidate){return candidate.key==game.key;});
    if(existing==g_games.end()) g_games.emplace_back(std::move(game));
    else {
      const bool metadataUnchanged=existing->fingerprint==game.fingerprint;
      if(metadataUnchanged){
        game.cover=existing->cover;game.triedCover=existing->triedCover;
        game.coverQueued=existing->coverQueued;game.coverRequest=existing->coverRequest;
        game.coverAt=existing->coverAt;game.coverUse=existing->coverUse;
        game.background=existing->background;game.triedBackground=existing->triedBackground;
        game.backgroundQueued=existing->backgroundQueued;game.backgroundRequest=existing->backgroundRequest;
        game.backgroundUse=existing->backgroundUse;
      }else releaseGameArtwork(*existing);
      *existing=std::move(game);
    }
  }
  if(!batch.empty()){
    state->unsortedPublished+=batch.size();
    // Keep the first maximum-sized page ordered, then amortize sorting as the
    // library grows instead of sorting the whole vector for every tiny batch.
    if(g_games.size()<=24||state->unsortedPublished>=16){
      applySort();state->unsortedPublished=0;
    }else rebuildVisibleGames();
  }
  bool readyEmpty=false;
  { std::lock_guard<std::mutex> lock(state->mutex); readyEmpty=state->ready.empty(); }
  if(state->done.load()&&readyEmpty){
    if(state->worker.joinable()) state->worker.join();
    if(state->replace&&!state->cleared){
      for(Game &game:g_games) releaseGameArtwork(game);
      g_games.clear(); state->cleared=true;
      rebuildVisibleGames();
    } else if(!state->replace){
      for(auto iterator=g_games.begin();iterator!=g_games.end();){
        const bool targeted=std::any_of(state->completedSources.begin(),state->completedSources.end(),
          [&](const std::string &source){return pathAtOrBelow(iterator->path,source);});
        if(targeted&&!state->foundPaths.count(pathIdentity(iterator->path))){
          releaseGameArtwork(*iterator);
          iterator=g_games.erase(iterator);
        } else ++iterator;
      }
      applySort();
    }
    if(state->replace) g_containerTitles=std::move(state->refreshedContainerTitles);
    else for(const KV &entry:state->refreshedContainerTitles.kv)
      storeSet(g_containerTitles,entry.k.c_str(),entry.v.c_str());
    storeSave(g_containerTitles,CONTAINER_TITLES_INI);
    if(state->replace) g_gameIdentities=std::move(state->refreshedIdentities);
    else for(const KV &entry:state->refreshedIdentities.kv)
      storeSet(g_gameIdentities,entry.k.c_str(),entry.v.c_str());
    storeSave(g_gameIdentities,GAME_IDENTITIES_INI);
    storeSave(g_titles,TITLES_INI); storeSave(g_recent,RECENT_INI);
    applySort();
    g_libraryScan.reset();
  }
  return !batch.empty();
}

static void removeGamesFromUsbDevices(const std::unordered_set<std::string> &deviceIds) {
  if(deviceIds.empty()) return;
  for(auto iterator=g_games.begin();iterator!=g_games.end();){
    if(!iterator->storageId.empty()&&deviceIds.count(iterator->storageId)){
      releaseGameArtwork(*iterator);
      iterator=g_games.erase(iterator);
    } else ++iterator;
  }
  applySort();
}
static std::string coverPath(const Game &g) { return std::string(COVERS_DIR) + "/" + g.key + ".png"; }
static std::string backgroundPath(const Game &game){
  return std::string(COVERS_DIR)+"/"+game.key+".background.png";
}

static std::string artworkKey(const Game &game,const char *field){
  return "Artwork/"+game.key+"/"+field;
}

static std::string existingCoverPath(const Game &g) {
  return coverPath(g);
}

static Game *findGameByKey(const std::string &key) {
  if(key.empty()) return nullptr;
  const std::string folded=foldedKey(key);
  for (auto &game : g_games)
    if (foldedKey(game.key)==folded||foldedKey(game.legacyKey)==folded) return &game;
  return nullptr;
}

static constexpr int COVER_REQUEST_BUDGET = 48;
static constexpr int COVER_UPLOAD_BUDGET = 2;
static constexpr size_t COVER_JOB_LIMIT = 96;
static constexpr size_t COVER_READY_LIMIT = 4;
static int g_cover_budget = 1 << 30;

struct CoverDecodeJob {
  std::string key;
  bool background=false;
  std::vector<std::string> paths;
  Uint64 request=0;
  Uint64 epoch=0;
};
struct CoverDecodeResult {
  std::string key;
  bool background=false;
  Uint64 request=0;
  Uint64 epoch=0;
  int width=0,height=0;
  std::vector<Uint8> pixels;
};
static std::mutex g_coverDecodeMutex;
static std::condition_variable g_coverDecodeCondition;
static std::deque<CoverDecodeJob> g_coverDecodeJobs;
static std::deque<CoverDecodeResult> g_coverDecodeReady;
static std::thread g_coverDecodeWorker;
static bool g_coverDecodeStarted=false,g_coverDecodeStop=false;
static Uint64 g_coverDecodeEpoch=1,g_coverRequestSerial=0;

static std::vector<std::string> coverCandidatePaths(const Game &game){
  std::vector<std::string> paths{coverPath(game)};
  if(!game.iconPath.empty()&&game.iconPath!=paths.front())paths.emplace_back(game.iconPath);
  return paths;
}

static CoverDecodeResult decodeCover(const CoverDecodeJob &job) {
  CoverDecodeResult result;result.key=job.key;result.background=job.background;result.request=job.request;result.epoch=job.epoch;
  SDL_Surface *source=nullptr;
  for(const std::string &path:job.paths){source=IMG_Load(path.c_str());if(source)break;}
  if(!source||source->w<1||source->h<1||source->w>8192||source->h>8192||
     (Uint64)source->w*(Uint64)source->h>16ull*1024*1024){
    if(source)SDL_FreeSurface(source);
    return result;
  }
  const int maxWidth=job.background?1280:360,maxHeight=job.background?720:540;
  int width=source->w,height=source->h;
  if(width>maxWidth){height=(int)((long long)height*maxWidth/width);width=maxWidth;}
  if(height>maxHeight){width=(int)((long long)width*maxHeight/height);height=maxHeight;}
  width=std::max(1,width);height=std::max(1,height);
  SDL_Surface *rgba=SDL_CreateRGBSurfaceWithFormat(0,width,height,32,SDL_PIXELFORMAT_RGBA32);
  if(!rgba){SDL_FreeSurface(source);return result;}
  SDL_BlendMode blend=SDL_BLENDMODE_NONE;SDL_GetSurfaceBlendMode(source,&blend);
  SDL_SetSurfaceBlendMode(source,SDL_BLENDMODE_NONE);
  const bool converted=SDL_BlitScaled(source,nullptr,rgba,nullptr)==0;
  SDL_SetSurfaceBlendMode(source,blend);SDL_FreeSurface(source);
  if(!converted){SDL_FreeSurface(rgba);return result;}
  const bool mustLock=SDL_MUSTLOCK(rgba);
  if(mustLock&&SDL_LockSurface(rgba)!=0){SDL_FreeSurface(rgba);return result;}
  result.pixels.resize((size_t)width*(size_t)height*4);
  for(int row=0;row<height;row++)memcpy(
      result.pixels.data()+(size_t)row*(size_t)width*4,
      (const Uint8*)rgba->pixels+(size_t)row*(size_t)rgba->pitch,(size_t)width*4);
  if(mustLock)SDL_UnlockSurface(rgba);
  SDL_FreeSurface(rgba);result.width=width;result.height=height;
  return result;
}

static void coverDecodeThread(){
  for(;;){
    CoverDecodeJob job;
    {
      std::unique_lock<std::mutex> lock(g_coverDecodeMutex);
      g_coverDecodeCondition.wait(lock,[]{return g_coverDecodeStop||
          (!g_coverDecodeJobs.empty()&&g_coverDecodeReady.size()<COVER_READY_LIMIT);});
      if(g_coverDecodeStop)return;
      job=std::move(g_coverDecodeJobs.front());g_coverDecodeJobs.pop_front();
    }
    CoverDecodeResult result=decodeCover(job);bool publish=false;
    {
      std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
      if(!g_coverDecodeStop&&job.epoch==g_coverDecodeEpoch){
        g_coverDecodeReady.emplace_back(std::move(result));publish=true;
      }
    }
    if(publish)wakeUiFromWorker(0x434f5652);
  }
}

static void startCoverDecodeWorker(){
  std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
  if(g_coverDecodeStarted)return;
  g_coverDecodeStop=false;g_coverDecodeStarted=true;
  g_coverDecodeWorker=std::thread(coverDecodeThread);
}

static void stopCoverDecodeWorker(){
  {
    std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
    if(!g_coverDecodeStarted)return;
    g_coverDecodeStop=true;g_coverDecodeJobs.clear();g_coverDecodeReady.clear();
  }
  g_coverDecodeCondition.notify_all();
  if(g_coverDecodeWorker.joinable())g_coverDecodeWorker.join();
  std::lock_guard<std::mutex> lock(g_coverDecodeMutex);g_coverDecodeStarted=false;
}

static void cancelQueuedCoverDecodes() {
  {
    std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
    ++g_coverDecodeEpoch;g_coverDecodeJobs.clear();g_coverDecodeReady.clear();
  }
  for(Game &game:g_games){game.coverQueued=game.backgroundQueued=false;game.coverRequest=game.backgroundRequest=0;}
  g_coverDecodeCondition.notify_all();
}

static void queueCoverDecode(Game &game,bool priority,bool background=false) {
  bool &queued=background?game.backgroundQueued:game.coverQueued;
  bool &tried=background?game.triedBackground:game.triedCover;
  Uint64 &request=background?game.backgroundRequest:game.coverRequest;
  if((background?game.background:game.cover)||tried) return;
  if(queued){
    if(priority){
      std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
      const auto found=std::find_if(g_coverDecodeJobs.begin(),g_coverDecodeJobs.end(),
          [&](const CoverDecodeJob &job){return job.request==request;});
      if(found!=g_coverDecodeJobs.end()&&found!=g_coverDecodeJobs.begin()){
        CoverDecodeJob job=std::move(*found);g_coverDecodeJobs.erase(found);
        g_coverDecodeJobs.emplace_front(std::move(job));g_coverDecodeCondition.notify_one();
      }
    }
    return;
  }
  if(g_cover_budget<=0)return;
  --g_cover_budget;
  CoverDecodeJob job;job.key=game.key;job.background=background;
  job.paths=background?std::vector<std::string>{backgroundPath(game)}:coverCandidatePaths(game);
  job.request=++g_coverRequestSerial;request=job.request;queued=true;
  CoverDecodeJob dropped;bool didDrop=false;
  {
    std::lock_guard<std::mutex> lock(g_coverDecodeMutex);job.epoch=g_coverDecodeEpoch;
    if(g_coverDecodeJobs.size()>=COVER_JOB_LIMIT){
      dropped=std::move(g_coverDecodeJobs.back());g_coverDecodeJobs.pop_back();didDrop=true;
    }
    if(priority)g_coverDecodeJobs.emplace_front(std::move(job));
    else g_coverDecodeJobs.emplace_back(std::move(job));
  }
  if(didDrop) if(Game *old=findGameByKey(dropped.key)){
    Uint64 &oldRequest=dropped.background?old->backgroundRequest:old->coverRequest;
    if(oldRequest==dropped.request){
      (dropped.background?old->backgroundQueued:old->coverQueued)=false;
      oldRequest=0;
    }
  }
  g_coverDecodeCondition.notify_one();
}

static void touchCover(Game &g) {
  if (g.cover) g.coverUse = ++g_coverUseSerial;
}

static void evictLeastRecentlyUsedCover() {
  Game *victim = nullptr;
  for (auto &candidate : g_games)
    if (candidate.cover && (!victim || candidate.coverUse < victim->coverUse)) victim = &candidate;
  if (!victim) return;
  SDL_DestroyTexture(victim->cover);
  victim->cover = nullptr;
  victim->coverUse = 0;
  victim->triedCover = false;
}

static void installCover(Game &g, SDL_Texture *cover) {
  if (!cover) return;
  size_t resident = 0;
  for (const auto &candidate : g_games) if (candidate.cover) resident++;
  if (resident >= COVER_CACHE_LIMIT) evictLeastRecentlyUsedCover();
  g.cover = cover;
  g.coverAt = SDL_GetTicks();
  touchCover(g);
}

static void installBackground(Game &game,SDL_Texture *texture){
  size_t resident=0;
  Game *victim=nullptr;
  for(Game &candidate:g_games){
    if(!candidate.background) continue;
    ++resident;
    if(candidate.key==g_backgroundCurrent||candidate.key==g_backgroundPrevious||candidate.key==g_backgroundTarget) continue;
    if(!victim||candidate.backgroundUse<victim->backgroundUse) victim=&candidate;
  }
  if(resident>=BACKGROUND_CACHE_LIMIT){
    if(!victim){ SDL_DestroyTexture(texture); game.triedBackground=false; return; }
    SDL_DestroyTexture(victim->background);victim->background=nullptr;
    victim->backgroundUse=0;victim->triedBackground=false;
  }
  game.background=texture;game.backgroundUse=++g_coverUseSerial;
}

static SDL_Texture *uploadCoverTexture(const CoverDecodeResult &result){
  if(result.width<1||result.height<1||result.pixels.empty()||!g_ren)return nullptr;
  SDL_Texture *texture=SDL_CreateTexture(g_ren,SDL_PIXELFORMAT_RGBA32,
      SDL_TEXTUREACCESS_STATIC,result.width,result.height);
  if(texture&&SDL_UpdateTexture(texture,nullptr,result.pixels.data(),result.width*4)!=0){
    SDL_DestroyTexture(texture);texture=nullptr;
  }
  if(!texture){
    SDL_Surface *surface=SDL_CreateRGBSurfaceWithFormatFrom(
        const_cast<Uint8*>(result.pixels.data()),result.width,result.height,
        32,result.width*4,SDL_PIXELFORMAT_RGBA32);
    if(surface){texture=SDL_CreateTextureFromSurface(g_ren,surface);SDL_FreeSurface(surface);}
  }
  if(texture)SDL_SetTextureBlendMode(texture,SDL_BLENDMODE_BLEND);
  return texture;
}

static void pumpCoverDecodeResults() {
  int uploads=0,processed=0;
  while(processed<12){
    CoverDecodeResult result;
    {
      std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
      if(g_coverDecodeReady.empty())break;
      if(!g_coverDecodeReady.front().pixels.empty()&&uploads>=COVER_UPLOAD_BUDGET)break;
      result=std::move(g_coverDecodeReady.front());g_coverDecodeReady.pop_front();
    }
    g_coverDecodeCondition.notify_one();++processed;
    Game *game=findGameByKey(result.key);
    if(!game||result.epoch!=g_coverDecodeEpoch||
       (result.background?game->backgroundRequest:game->coverRequest)!=result.request)continue;
    (result.background?game->backgroundQueued:game->coverQueued)=false;
    (result.background?game->triedBackground:game->triedCover)=true;
    if(!result.pixels.empty()){
      SDL_Texture *texture=uploadCoverTexture(result);++uploads;
      if(texture){
        if(result.background) installBackground(*game,texture);
        else installCover(*game,texture);
      }
    }
  }
}

static void ensureCover(Game &g,bool priority=false) {
  if (g.cover) { touchCover(g); return; }
  queueCoverDecode(g,priority);
}
static void reloadCover(Game &g) {
  if (g.cover) { SDL_DestroyTexture(g.cover); g.cover = nullptr; }
  g.coverUse=0;g.triedCover=false;g.coverQueued=false;g.coverRequest=0;
  g_cover_budget=std::max(g_cover_budget,1);queueCoverDecode(g,true);
}

static void reloadBackground(Game &game){
  if(game.background) SDL_DestroyTexture(game.background);
  game.background=nullptr;game.backgroundUse=0;game.triedBackground=false;
  game.backgroundQueued=false;game.backgroundRequest=0;
}

static SDL_Rect fitArtworkRect(int width,int height,const SDL_Rect &bounds){
  if(width<1||height<1||bounds.w<1||bounds.h<1) return {bounds.x,bounds.y,0,0};
  int w=bounds.w,h=std::max(1,(int)((long long)height*w/width));
  if(h>bounds.h){ h=bounds.h;w=std::max(1,(int)((long long)width*h/height)); }
  return {bounds.x+(bounds.w-w)/2,bounds.y+(bounds.h-h)/2,w,h};
}

static void drawBackgroundArtwork(const std::string &key,Uint8 alpha){
  Game *game=findGameByKey(key);
  if(!game||!alpha) return;
  SDL_Texture *texture=game->background?game->background:game->triedBackground?game->cover:nullptr;
  if(!texture) return;
  if(game->background) game->backgroundUse=++g_coverUseSerial;
  else touchCover(*game);
  int width=0,height=0;SDL_QueryTexture(texture,nullptr,nullptr,&width,&height);
  if(width<1||height<1) return;
  SDL_Rect src{0,0,width,height},destination{0,0,SW,SH};
  if((long long)width*SH>(long long)height*SW){src.w=height*SW/SH;src.x=(width-src.w)/2;}
  else {src.h=width*SH/SW;src.y=(height-src.h)/2;}
  SDL_SetTextureColorMod(texture,205,205,205);SDL_SetTextureAlphaMod(texture,alpha);
  SDL_RenderCopy(g_ren,texture,&src,&destination);
  SDL_SetTextureColorMod(texture,255,255,255);SDL_SetTextureAlphaMod(texture,255);
}

static void drawClassicBackground(){
  Game *target=findGameByKey(g_backgroundTarget);
  bool ready=!target;
  if(target){
    if(target->background) target->backgroundUse=++g_coverUseSerial;
    else queueCoverDecode(*target,true,true);
    if(target->triedBackground&&!target->background) ensureCover(*target,true);
    ready=target->background||(target->triedBackground&&(target->cover||target->triedCover));
  }
  if(ready&&g_backgroundCurrent!=g_backgroundTarget){
    g_backgroundPrevious=g_backgroundCurrent;g_backgroundCurrent=g_backgroundTarget;
    g_backgroundSince=SDL_GetTicks();
  }
  const Uint32 elapsed=SDL_GetTicks()-g_backgroundSince;
  const Uint8 alpha=!g_uiAnimations||elapsed>=300?255:(Uint8)(elapsed*255/300);
  if(alpha==255) g_backgroundPrevious.clear();
  else g_redrawUntil=SDL_GetTicks()+100;
  drawBackgroundArtwork(g_backgroundPrevious,255);
  drawBackgroundArtwork(g_backgroundCurrent,alpha);
  fillRect(0,0,SW,SH,{0,0,0,25});
  drawGradient({0,0,SW*2/3,SH},{0,0,0,120},{0,0,0,0},true);
  drawGradient({0,SH/2,SW,SH-SH/2},{0,0,0,0},{0,0,0,220});
}

static bool promptTextMode(const char *header, const char *initial, char *out, size_t outSize,
                           bool password, bool allowEmpty,
                           const char *subText=nullptr, const char *guideText=nullptr) {
  SwkbdConfig kbd;
  out[0] = 0;
  if (R_FAILED(swkbdCreate(&kbd, 0))) return false;
  if(password) swkbdConfigMakePresetPassword(&kbd); else swkbdConfigMakePresetDefault(&kbd);
  if (header) swkbdConfigSetHeaderText(&kbd, header);
  if (subText) swkbdConfigSetSubText(&kbd, subText);
  if (guideText) swkbdConfigSetGuideText(&kbd, guideText);
  if (initial && *initial) swkbdConfigSetInitialText(&kbd, initial);
  swkbdConfigSetStringLenMax(&kbd, (u32)(outSize - 1));
  Result rc = swkbdShow(&kbd, out, outSize);
  swkbdClose(&kbd);
  return R_SUCCEEDED(rc) && (allowEmpty || out[0]);
}
static bool promptText(const char *header, const char *initial, char *out, size_t outSize) {
  return promptTextMode(header,initial,out,outSize,false,false);
}

template<size_t N>
static bool promptTextStatic(const char (&header)[N],const char *initial,char *out,size_t outSize) {
  return promptText(LauncherLocalization::Translate(header).data(),initial,out,outSize);
}

template<size_t N>
static bool promptTextModeStatic(const char (&header)[N],const char *initial,char *out,size_t outSize,
                                 bool password,bool allowEmpty,const char *subText=nullptr,
                                 const char *guideText=nullptr) {
  return promptTextMode(LauncherLocalization::Translate(header).data(),initial,out,outSize,
                        password,allowEmpty,subText,guideText);
}

static bool folderIsExtractedTitle(const std::string &dir);
static bool pathIsInstallable(const std::string &path, bool directory);
static void installFromPath(const std::string &picked);

static void beginScreenFx(){
  g_fxT=SDL_GetTicks(); g_redrawUntil=g_fxT+220;
  g_footHits.clear();
  g_libraryTriggers[0]=g_libraryTriggers[1]=false;
}

static void drawFadeIn(){
  if(!g_uiAnimations) return;
  const int D = 160; int el = (int)(SDL_GetTicks() - g_fxT);
  if (el < D) fillRect(0,0,SW,SH,(SDL_Color){0,0,0,(Uint8)(200*(D-el)/D)});
}

// Where a page's content goes: below the header, beside the categories in the settings.
static SDL_FRect pagePanel(){
  const float x=ui::Margin()+(g_rail?ui::RailWidth()+ui::RAIL_GAP:0);
  return {x,ui::TOP,SW-ui::Margin()-x,SH-ui::TOP-ui::FOOTER_HEIGHT-22};
}

static void drawRailCategories(){
  std::vector<ui::Category> categories=g_rail->categories;
  for(ui::Category &category:categories) category.label=uiText(category.label.c_str());
  ui::DrawCategories(categories,g_rail->selected,g_rail->focused);
}

static SDL_FRect drawPageFrame(const std::string &title,const std::string &detail,const std::string &context){
  clearUiBackground();
  fillRect(0,0,SW,SH,{6,11,21,110});
  if(!g_rail) ui::PageHeader(title,detail,context);
  else {
    const std::string &category=g_rail->categories[g_rail->selected].label;
    if(g_rail->depth>1) ui::PageHeader(title,detail.empty()?uiText(category.c_str()):detail,context);
    else ui::PageHeader(tr("Settings"),uiText(g_rail->detail.c_str()),context);
    drawRailCategories();
  }
  return pagePanel();
}

// What an event does to the settings' categories: nothing, something, or the page has to close.
enum class RailInput { Page, Handled, Leave };
static RailInput railInput(const SDL_Event &event,TouchKind touch,int x,int y,bool leftChangesValue){
  if(!g_rail) return RailInput::Page;
  Rail &rail=*g_rail;
  const int count=(int)rail.categories.size();
  const auto show=[&](int index){ rail.jump=(index+count)%count; return RailInput::Leave; };
  if(touch==TOUCH_TAP){
    for(int index=0;index<count;index++){
      if(!ui::Contains(ui::CategoryRect(index,count),(float)x,(float)y)) continue;
      uiAudioPlay(UiSound::Navigate);
      rail.focused=false;
      return index==rail.selected&&rail.depth<=1?RailInput::Handled:show(index);
    }
    const SDL_FRect panel=pagePanel();
    if(ui::Contains(panel,(float)x,(float)y)) rail.focused=false;
    return RailInput::Page;
  }
  if(event.type!=SDL_CONTROLLERBUTTONDOWN) return RailInput::Page;
  const int button=event.cbutton.button;
  if(button==SDL_CONTROLLER_BUTTON_LEFTSHOULDER) return show(rail.selected-1);
  if(button==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) return show(rail.selected+1);
  if(rail.focused){
    if(button==SDL_CONTROLLER_BUTTON_DPAD_UP) return show(rail.selected-1);
    if(button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) return show(rail.selected+1);
    if(button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT||button==BTN_CONFIRM) rail.focused=false;
    else if(button==BTN_X) rail.info(rail.selected);
    else if(button==BTN_CANCEL){ rail.left=true; return RailInput::Leave; }
    return RailInput::Handled;
  }
  if((button==BTN_CANCEL&&rail.depth<=1)||(button==SDL_CONTROLLER_BUTTON_DPAD_LEFT&&!leftChangesValue)){
    rail.focused=true;
    return RailInput::Handled;
  }
  return RailInput::Page;
}

static void drawPageHints(const std::vector<FootItem> &items){
  if(g_rail&&g_rail->focused) drawFooterHints({{"A","Open"},{"X","Info"},{"B","Back"}});
  else drawFooterHints(items);
}

static void drawRows(ui::List &list,int selection,const std::function<ui::Row(int)> &row){
  list.Draw(g_rail&&g_rail->focused?-1:selection,row);
}

// What an event does on a page of rows. Moves the selection by itself.
struct RowInput {
  enum Kind { None, Back, Choose, Step, Button } kind=None;
  int value=0;   // the direction of Step, or the controller button
};

static RowInput rowInput(const SDL_Event &event,const ui::List &list,int count,int &sel,
                         const std::function<ui::Row(int)> &row){
  pumpStick(event);
  int x=0,y=0;
  const TouchKind touch=touchFeed(event,&x,&y);
  const ui::Row current=count?row(sel):ui::Row{};
  const bool stepped=count&&current.kind==ui::Row::Stepped&&current.enabled;
  switch(railInput(event,touch,x,y,stepped)){
    case RailInput::Leave: return {RowInput::Back};
    case RailInput::Handled: return {};
    case RailInput::Page: break;
  }
  if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN){
    const int previous=sel;
    sel=std::clamp(sel+(touch==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps,0,std::max(0,count-1));
    if(sel!=previous) uiAudioPlay(UiSound::Navigate);
    return {};
  }
  if(touch==TOUCH_TAP){
    if(y<ui::TOP-8) return {RowInput::Back};
    const int hit=list.Hit((float)x,(float)y);
    if(hit<0||hit>=count) return {};
    sel=hit;
    const ui::Row item=row(hit);
    if(!item.enabled) return {};
    uiAudioPlay(UiSound::Confirm);
    const int arrow=list.HitArrow(item,(float)x);
    return arrow?RowInput{RowInput::Step,arrow}:RowInput{RowInput::Choose};
  }
  if((touch==TOUCH_SWIPE_L||touch==TOUCH_SWIPE_R)&&stepped&&!(g_rail&&g_rail->focused))
    return {RowInput::Step,touch==TOUCH_SWIPE_L?-1:1};
  if(event.type!=SDL_CONTROLLERBUTTONDOWN) return {};
  const int button=event.cbutton.button;
  switch(button){
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
      // Also to disabled rows: their info says what they need.
      if(count) sel=(sel+(button==SDL_CONTROLLER_BUTTON_DPAD_UP?count-1:1))%count;
      return {};
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
      return stepped?RowInput{RowInput::Step,button==SDL_CONTROLLER_BUTTON_DPAD_LEFT?-1:1}:RowInput{};
    case BTN_CONFIRM: return count&&current.enabled?RowInput{RowInput::Choose}:RowInput{};
    case BTN_CANCEL: return {RowInput::Back};
    default: return {RowInput::Button,button};
  }
}

// A line of text in an otherwise empty page.
static void drawPageNote(const SDL_FRect &panel,const std::string &text){
  ui::Round(panel,22,ui::TILE);
  const auto lines=ui::Wrap(text,panel.w-120,20);
  ui::Wrapped(panel.x+60,panel.y+(panel.h-lines.size()*ui::LineHeight(20))/2,panel.w-120,text,20,8,ui::SOFT,0);
}

// What is being done, on an otherwise empty screen.
static void drawStatus(const std::string &title,const std::string &detail,double progress=-1,const std::string &extra={}){
  clearUiBackground();
  fillRect(0,0,SW,SH,{6,11,21,110});
  constexpr float inset=40;
  const float width=ui::PopupWidth(840);
  const float height=(detail.empty()?110:150)+(progress>=0?46:0)+(extra.empty()?0:34);
  const float x=(SW-width)/2,y=std::round((SH-height)/2);
  ui::Round({x,y,width,height},22,ui::TILE);
  ui::Line({x+inset,y+34,width-inset*2,40},title,27,ui::INK,0,true,true);
  ui::Line({x+inset,y+84,width-inset*2,32},detail,20,ui::SOFT,0,true);
  float bottom=y+(detail.empty()?100:140);
  if(progress>=0){
    ui::Progress({x+inset,bottom,width-inset*2,12},progress);
    bottom+=30;
  }
  ui::Line({x+inset,bottom-4,width-inset*2,28},extra,18,ui::SOFT,0);
}

static void drawCancelHint(bool cancelled){
  if(cancelled) drawLauncherMark();
  else drawFooterHints({{"B","Cancel"}});
}

// For work that keeps the launcher busy until it's done.
static void showStatus(const std::string &title,const std::string &detail){
  drawStatus(title,detail);
  drawLauncherMark();
  SDL_RenderPresent(g_ren);
}

struct FileClipboard {
  std::string path;
  bool move=false;
};
static FileClipboard g_fileClipboard;

static bool filesystemRoot(const std::string &path) {
  std::string normalized=normalizeLocationPath(path);
  size_t colon=normalized.find(':');
  if(colon==std::string::npos) return normalized=="/";
  for(size_t i=colon+1;i<normalized.size();i++) if(normalized[i]!='/') return false;
  return true;
}

static std::string parentFolder(const std::string &path) {
  std::string normalized=normalizeLocationPath(path);
  if(filesystemRoot(normalized)) return {};
  size_t slash=normalized.find_last_of('/');
  if(slash==std::string::npos) return {};
  size_t colon=normalized.find(':');
  if(colon!=std::string::npos && slash<=colon+1) return normalized.substr(0,colon+2);
  return normalized.substr(0,slash);
}

static std::string fileNameOf(const std::string &path) {
  std::string normalized=normalizeLocationPath(path);
  size_t slash=normalized.find_last_of('/');
  return slash==std::string::npos?normalized:normalized.substr(slash+1);
}

static std::string deviceOf(const std::string &path) {
  size_t colon=path.find(':');
  return foldedKey(colon==std::string::npos?std::string{}:path.substr(0,colon));
}

static bool pathAtOrBelow(const std::string &path,const std::string &root) {
  std::string candidate=pathIdentity(path), base=pathIdentity(root);
  if(base.empty()||candidate.size()<base.size()||candidate.compare(0,base.size(),base)!=0) return false;
  if(candidate.size()==base.size()) return true;
  return base.back()=='/'||candidate[base.size()]=='/';
}



static void replaceSavedPathPrefix(const std::string &oldPath,const std::string &newPath) {
  const std::string normalizedOld=normalizeLocationPath(oldPath);
  const std::string normalizedNew=normalizeLocationPath(newPath);
  const std::string oldIdentity=pathIdentity(normalizedOld);
  auto replace=[&](std::vector<std::string> &paths){
    for(auto &path:paths){
      const std::string normalizedPath=normalizeLocationPath(path);
      const std::string identity=pathIdentity(normalizedPath);
      if(identity==oldIdentity) path=normalizedNew;
      else if(identity.size()>oldIdentity.size() && identity.compare(0,oldIdentity.size(),oldIdentity)==0 && identity[oldIdentity.size()]=='/')
        path=normalizeLocationPath(normalizedNew+normalizedPath.substr(normalizedOld.size()));
    }
  };
  auto sources=loadGameSources(); replace(sources); saveGameSources(sources);
  auto favorites=loadFavoriteFolders(); replace(favorites); saveFavoriteFolders(favorites);
  if(!g_fileClipboard.path.empty() && pathAtOrBelow(g_fileClipboard.path,normalizedOld)){
    const std::string clipboardPath=normalizeLocationPath(g_fileClipboard.path);
    g_fileClipboard.path=normalizeLocationPath(normalizedNew+clipboardPath.substr(normalizedOld.size()));
  }
  g_rescanAfterSettings=true;
}

static void removeSavedPathsBelow(const std::string &root) {
  auto sources=loadGameSources();
  sources.erase(std::remove_if(sources.begin(),sources.end(),[&](const std::string &path){ return pathAtOrBelow(path,root); }),sources.end());
  saveGameSources(sources);
  auto favorites=loadFavoriteFolders();
  favorites.erase(std::remove_if(favorites.begin(),favorites.end(),[&](const std::string &path){ return pathAtOrBelow(path,root); }),favorites.end());
  saveFavoriteFolders(favorites);
  if(!g_fileClipboard.path.empty()&&pathAtOrBelow(g_fileClipboard.path,root)) g_fileClipboard={};
  g_rescanAfterSettings=true;
}

static bool validEntryName(const std::string &name) {
  if(name.empty()||name=="."||name==".."||name.size()>255) return false;
  for(unsigned char c:name) if(c<' '||c=='/'||c=='\\'||c==':') return false;
  return true;
}

static bool removeTreeInternal(const std::string &path) {
  if(filesystemRoot(path)) return false;
  struct stat st{};
  if(lstat(path.c_str(),&st)!=0) return errno==ENOENT;
  if(S_ISREG(st.st_mode)||S_ISLNK(st.st_mode)) return remove(path.c_str())==0;
  if(!S_ISDIR(st.st_mode)) return false;
  DIR *dir=opendir(path.c_str()); if(!dir) return false;
  bool ok=true; struct dirent *entry;
  while(ok&&(entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    ok=removeTreeInternal(join(path,entry->d_name));
  }
  if(closedir(dir)!=0) ok=false;
  return ok&&rmdir(path.c_str())==0;
}

struct TransferState {
  uint64_t total=0;
  std::atomic<uint64_t> done{0};
  std::string current,error;
  std::vector<unsigned char> buffer=std::vector<unsigned char>(1<<18);
  std::mutex detailMutex;
  std::atomic<bool> cancelled{false};
};

static void setTransferDetail(TransferState &state,const std::string &current,const std::string &error={}) {
  std::lock_guard<std::mutex> lock(state.detailMutex);
  if(!current.empty()) state.current=current;
  if(!error.empty()) state.error=error;
}

static std::string transferError(TransferState &state) {
  std::lock_guard<std::mutex> lock(state.detailMutex);
  return state.error;
}

static bool transferFrame(TransferState &state) {
  if(!beginUiFrame()){ state.cancelled.store(true); return false; }
  SDL_Event event;
  while(pollUiEvent(event)){
    pumpStick(event);
    int tx=0,ty=0;
    touchFeed(event,&tx,&ty);
    if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL) state.cancelled.store(true);
  }
  std::string current;
  { std::lock_guard<std::mutex> lock(state.detailMutex); current=state.current; }
  const uint64_t done=state.done.load(std::memory_order_relaxed);
  const uint64_t progress=state.total?std::min(done,state.total):0;
  char text[96];
  const int percent=state.total?(int)(progress*100/state.total):0;
  snprintf(text,sizeof(text),"%d%%  -  %.1f / %.1f MiB",percent,done/1048576.0,state.total/1048576.0);
  const bool cancelled=state.cancelled.load();
  drawStatus(uiText("File transfer"),cancelled?uiText("Cancelling..."):current,state.total?(double)done/state.total:0.0,text);
  drawCancelHint(cancelled);
  SDL_RenderPresent(g_ren);
  return !cancelled;
}

static bool measureTree(const std::string &path,TransferState &state) {
  if(state.cancelled.load(std::memory_order_relaxed)) return false;
  struct stat st{};
  if(lstat(path.c_str(),&st)!=0){ setTransferDetail(state,{},"Source is no longer available"); return false; }
  if(S_ISREG(st.st_mode)){ state.total+=(uint64_t)st.st_size; return true; }
  if(!S_ISDIR(st.st_mode)){ setTransferDetail(state,{},"Unsupported file type"); return false; }
  DIR *dir=opendir(path.c_str()); if(!dir){ setTransferDetail(state,{},"Could not open a source folder"); return false; }
  bool ok=true; struct dirent *entry;
  while(ok&&!state.cancelled.load(std::memory_order_relaxed)&&(entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    ok=measureTree(join(path,entry->d_name),state);
  }
  if(closedir(dir)!=0) ok=false;
  return ok;
}

static bool copyFileAtomic(const std::string &source,const std::string &destination,TransferState &state) {
  setTransferDetail(state,fileNameOf(source));
  const std::string partial=destination+".cemu-part", backup=destination+".cemu-old";
  remove(partial.c_str());
  FILE *input=fopen(source.c_str(),"rb");
  if(!input){ setTransferDetail(state,{},"Could not open the source file"); return false; }
  FILE *output=fopen(partial.c_str(),"wb");
  if(!output){ fclose(input); setTransferDetail(state,{},"Could not create the destination file"); return false; }
  bool ok=true;
  while(ok&&!state.cancelled.load(std::memory_order_relaxed)){
    size_t count=fread(state.buffer.data(),1,state.buffer.size(),input);
    if(count){
      if(fwrite(state.buffer.data(),1,count,output)!=count){ setTransferDetail(state,{},"Write failed; check free space and permissions"); ok=false; break; }
      state.done.fetch_add(count,std::memory_order_relaxed);
    }
    if(count<state.buffer.size()){
      if(ferror(input)){ setTransferDetail(state,{},"Read failed"); ok=false; }
      break;
    }
  }
  if(state.cancelled.load()) ok=false;
  if(ok&&fflush(output)!=0){ setTransferDetail(state,{},"Could not flush the destination file"); ok=false; }
  if(ok&&fsync(fileno(output))!=0){ setTransferDetail(state,{},"Could not commit the destination file"); ok=false; }
  if(fclose(input)!=0&&ok){ setTransferDetail(state,{},"Could not close the source file"); ok=false; }
  if(fclose(output)!=0&&ok){ setTransferDetail(state,{},"Could not close the destination file"); ok=false; }
  if(!ok||state.cancelled.load()){ remove(partial.c_str()); return false; }
  struct stat destinationStat{}; bool existed=stat(destination.c_str(),&destinationStat)==0;
  if(existed){
    struct stat backupStat{};
    if(lstat(backup.c_str(),&backupStat)==0){ setTransferDetail(state,{},"A previous backup file blocks this operation"); remove(partial.c_str()); return false; }
    if(rename(destination.c_str(),backup.c_str())!=0){ setTransferDetail(state,{},"Could not preserve the existing destination"); remove(partial.c_str()); return false; }
  }
  if(rename(partial.c_str(),destination.c_str())!=0){
    if(existed) rename(backup.c_str(),destination.c_str());
    setTransferDetail(state,{},"Could not finalize the copied file"); remove(partial.c_str()); return false;
  }
  if(existed) remove(backup.c_str());
  return true;
}

static bool copyTree(const std::string &source,const std::string &destination,TransferState &state) {
  struct stat st{};
  if(lstat(source.c_str(),&st)!=0){ setTransferDetail(state,{},"Source is no longer available"); return false; }
  if(S_ISREG(st.st_mode)) return copyFileAtomic(source,destination,state);
  if(!S_ISDIR(st.st_mode)){ setTransferDetail(state,{},"Unsupported file type"); return false; }
  if(mkdir(destination.c_str(),0777)!=0){ setTransferDetail(state,{},"Could not create a destination folder"); return false; }
  DIR *dir=opendir(source.c_str());
  if(!dir){ setTransferDetail(state,{},"Could not open a source folder"); return false; }
  bool ok=true; struct dirent *entry;
  while(ok&&!state.cancelled.load()&&(entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    ok=copyTree(join(source,entry->d_name),join(destination,entry->d_name),state);
  }
  if(closedir(dir)!=0&&ok){ setTransferDetail(state,{},"Could not close a source folder"); ok=false; }
  return ok&&!state.cancelled.load();
}

static bool enoughFreeSpace(const std::string &folder,uint64_t bytes) {
  struct statvfs info{};
  if(statvfs(folder.c_str(),&info)!=0||!info.f_frsize) return true;
  return bytes<=static_cast<uint64_t>(info.f_bavail)*info.f_frsize;
}

static bool executePaste(const std::string &folder) {
  if(g_fileClipboard.path.empty()) return false;
  struct stat sourceStat{};
  if(lstat(g_fileClipboard.path.c_str(),&sourceStat)!=0){ modalMessageStatic("Paste failed",{"The copied item is no longer available."}); g_fileClipboard={}; return false; }
  const std::string destination=join(folder,fileNameOf(g_fileClipboard.path));
  if(pathIdentity(destination)==pathIdentity(g_fileClipboard.path) ||
     (S_ISDIR(sourceStat.st_mode)&&pathAtOrBelow(destination,g_fileClipboard.path))){
    modalMessageStatic("Paste failed",{"The destination cannot be inside the source."}); return false;
  }
  struct stat destinationStat{}; bool destinationExists=lstat(destination.c_str(),&destinationStat)==0;
  if(destinationExists&&S_ISDIR(sourceStat.st_mode)){
    modalMessageStatic("Folder already exists",{"Choose another destination or rename the folder first.",destination}); return false;
  }
  if(destinationExists&&!S_ISREG(destinationStat.st_mode)){
    modalMessageStatic("Paste failed",{"The destination is not a regular file."}); return false;
  }
  if(destinationExists&&!confirmBoxStatic("Replace existing file?",{fileNameOf(destination),"","The existing file will be replaced."},"Replace")) return false;

  bool sameDevice=deviceOf(g_fileClipboard.path)==deviceOf(destination);
  if(g_fileClipboard.move&&sameDevice){
    const std::string backup=destination+".cemu-old";
    bool preserved=false;
    if(destinationExists){
      struct stat backupStat{};
      if(lstat(backup.c_str(),&backupStat)==0||rename(destination.c_str(),backup.c_str())!=0){ modalMessageStatic("Move failed",{"Could not preserve the existing destination."}); return false; }
      preserved=true;
    }
    if(rename(g_fileClipboard.path.c_str(),destination.c_str())==0){
      if(preserved) remove(backup.c_str());
      replaceSavedPathPrefix(g_fileClipboard.path,destination);
      g_fileClipboard={}; toastStatic("Move complete"); return true;
    }
    if(preserved) rename(backup.c_str(),destination.c_str());
  }

  TransferState state;
  setTransferDetail(state,fileNameOf(g_fileClipboard.path));
  bool ok=false,measured=false,spaceAvailable=true;
  std::atomic<bool> complete{false};
  appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
  std::thread worker([&](){
    measured=measureTree(g_fileClipboard.path,state);
    if(measured&&!state.cancelled.load()) spaceAvailable=enoughFreeSpace(folder,state.total);
    if(measured&&spaceAvailable&&!state.cancelled.load())
      ok=copyTree(g_fileClipboard.path,destination,state);
    complete.store(true,std::memory_order_release);
    wakeUiFromWorker(0x46494c45);
  });
  while(!complete.load(std::memory_order_acquire)){
    transferFrame(state);
    waitForNextUiFrame();
  }
  worker.join();
  appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
  if(!measured&&!state.cancelled.load()){
    modalMessageStatic("Paste failed",{transferError(state)}); return false;
  }
  if(!spaceAvailable){
    modalMessageStatic("Not enough free space",{"The destination does not have enough available space."}); return false;
  }
  if(!ok&&S_ISDIR(sourceStat.st_mode)) removeTreeInternal(destination);
  if(ok&&g_fileClipboard.move){
    if(removeTreeInternal(g_fileClipboard.path)) replaceSavedPathPrefix(g_fileClipboard.path,destination);
    else { modalMessageStatic("Move incomplete",{"The copy completed, but the original could not be removed completely.","Review both locations before trying again."}); ok=false; }
  }
  if(ok){ g_rescanAfterSettings=true; if(g_fileClipboard.move) g_fileClipboard={}; toastStatic("Transfer complete"); }
  else if(state.cancelled.load()){ toastStatic("Transfer cancelled"); }
  else { std::string error=transferError(state); modalMessageStatic("Transfer failed",{error.empty()?"The file transfer could not be completed.":error}); }
  return ok;
}

static bool connectSmbInteractive(const SwitchStorage::SmbShare &share,
                                  bool reconnect,std::string &error) {
  std::atomic_bool cancel{false},complete{false};
  bool connected=false;
  std::thread worker([&]{
    connected=reconnect?SwitchStorage::ReconnectSmb(share.id,&error,&cancel):
                        SwitchStorage::MountSmb(share,&error,&cancel);
    complete=true; wakeUiFromWorker(0x534d4243);
  });
  while(!complete.load(std::memory_order_acquire)){
    if(!beginUiFrame()){ cancel=true; break; }
    SDL_Event event;
    while(pollUiEvent(event)){
      pumpStick(event); int x=0,y=0;
      touchFeed(event,&x,&y);
      if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL) cancel=true;
    }
    drawStatus(share.name.empty()?uiText("SMB network shares"):share.name,uiText(cancel.load()?"Cancelling...":"Connecting..."));
    drawCancelHint(cancel.load());
    SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
  if(worker.joinable()) worker.join();
  return connected&&!cancel.load();
}

static bool editSmbShare(SwitchStorage::SmbShare &share,bool creating) {
  const SettingsPage open;
  SwitchStorage::SmbShare edited=share;
  constexpr int fieldCount=7,saveRow=7,totalRows=8;
  int sel=0;
  bool done=false,saved=false;
  beginScreenFx();

  auto cleanServer=[&](){
    edited.server=trim(edited.server);
    if(edited.server.rfind("smb://",0)==0) edited.server.erase(0,6);
    while(!edited.server.empty()&&edited.server.back()=='/') edited.server.pop_back();
  };
  auto cleanShare=[&](){
    std::string combined=trim(edited.share);
    if(!edited.path.empty()) combined+="/"+edited.path;
    std::replace(combined.begin(),combined.end(),'\\','/');
    while(!combined.empty()&&combined.front()=='/') combined.erase(combined.begin());
    while(!combined.empty()&&combined.back()=='/') combined.pop_back();
    std::string normalized; bool slash=false;
    for(char value:combined){
      if(value=='/'){ if(slash) continue; slash=true; }
      else slash=false;
      normalized+=value;
    }
    size_t separator=normalized.find('/');
    edited.share=trim(normalized.substr(0,separator));
    edited.path=separator==std::string::npos?std::string{}:trim(normalized.substr(separator+1));
  };
  auto sharedFolder=[&](){ return edited.path.empty()?edited.share:edited.share+"/"+edited.path; };
  auto validate=[&](){
    edited.name=trim(edited.name); cleanServer(); cleanShare();
    if(edited.name.empty()){ modalMessageStatic("Display name required",{"Enter a name used to identify this share in Cemu."}); return false; }
    if(edited.server.empty()||edited.server.find('/')!=std::string::npos||edited.server.find('\\')!=std::string::npos){
      modalMessageStatic("Invalid SMB server",{"Enter only a host name or IP address.","Example: 192.168.1.20"}); return false;
    }
    bool invalidPath=edited.share.empty()||edited.share.find(':')!=std::string::npos;
    size_t start=0;
    while(!invalidPath&&start<=edited.path.size()){
      size_t slash=edited.path.find('/',start);
      std::string component=trim(edited.path.substr(start,slash==std::string::npos?std::string::npos:slash-start));
      if((component.empty()&&!edited.path.empty())||component=="."||component==".."||component.find(':')!=std::string::npos) invalidPath=true;
      if(slash==std::string::npos) break;
      start=slash+1;
    }
    if(invalidPath){
      modalMessageStatic("Invalid SMB share",{"Enter a share name, optionally followed by folders.","Do not include a drive letter or smb:// prefix."}); return false;
    }
    return true;
  };
  auto editField=[&](int index){
    char value[256]; bool accepted=false;
    if(index==0) accepted=promptTextModeStatic("SMB display name",edited.name.c_str(),value,sizeof(value),false,false,
      "Friendly name shown in the Cemu file browser.","Example: Living room NAS");
    else if(index==1) accepted=promptTextModeStatic("Server or IP address",edited.server.c_str(),value,sizeof(value),false,false,
      "Enter the network host only. Do not include smb:// or a folder.","Example: 192.168.1.20 or NAS.local");
    else if(index==2){ std::string folder=sharedFolder(); accepted=promptTextModeStatic("Shared folder",folder.c_str(),value,sizeof(value),false,false,
      "Enter the share and an optional folder path inside it.","Nested folders are supported."); }
    else if(index==3) accepted=promptTextModeStatic("Username",edited.user.c_str(),value,sizeof(value),false,true,
      "Account used by the SMB server. Leave blank for guest access.","Leave blank for guest");
    else if(index==4) accepted=promptTextModeStatic("Password",edited.password.c_str(),value,sizeof(value),true,true,
      "Password for the SMB account. It is stored in launcher.ini.","Leave blank when no password is required");
    else if(index==5) accepted=promptTextModeStatic("Workgroup",edited.domain.c_str(),value,sizeof(value),false,true,
      "Usually optional on a home network.","Example: WORKGROUP, or leave blank");
    if(!accepted) return;
    if(index==0) edited.name=value;
    else if(index==1){ edited.server=value; cleanServer(); }
    else if(index==2){ edited.share=value; edited.path.clear(); cleanShare(); }
    else if(index==3) edited.user=value;
    else if(index==4) edited.password=value;
    else if(index==5) edited.domain=value;
    beginScreenFx();
  };
  auto activate=[&](){
    if(sel<6) editField(sel);
    else if(sel==6) edited.autoMount=!edited.autoMount;
    else if(validate()){
      if(creating){
        std::unordered_set<std::string> ids;
        for(const auto &existing:loadSmbSharesFromStore()) ids.insert(existing.id);
        uint64_t seed=armGetSystemTick();
        do { char id[17]; snprintf(id,sizeof(id),"%08llx",(unsigned long long)(seed&0xffffffffULL)); edited.id=id; seed=seed*6364136223846793005ULL+1; } while(ids.count(edited.id));
      }
      share=std::move(edited); saved=true; done=true;
    }
  };

  static const char *labels[totalRows]={"Display name","Server / IP address","Shared folder","Username","Password",
                                        "Workgroup","Connect at startup",""};
  const auto row=[&](int index){
    const std::string values[fieldCount-1]={
      edited.name.empty()?uiText("Not set"):edited.name,
      edited.server.empty()?uiText("Not set"):edited.server,
      edited.share.empty()?uiText("Not set"):sharedFolder(),
      edited.user.empty()?uiText("Guest"):edited.user,
      edited.password.empty()?uiText("Not set"):std::string(std::min<size_t>(16,edited.password.size()),'*'),
      edited.domain.empty()?uiText("Optional"):edited.domain
    };
    ui::Row item;
    item.label=tr(index==saveRow?(creating?"Connect and save":"Save changes"):labels[index]);
    if(index==saveRow) item.icon=ui::Icon::Check;
    else if(index==fieldCount-1){ item.kind=ui::Row::Toggle; item.on=edited.autoMount; }
    else { item.kind=ui::Row::Opens; item.value=values[index]; }
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText(creating?"Add SMB network share":"Edit SMB network share"),edited.name);
    list.Layout(panel,totalRows,{{0,""},{saveRow,""}});
    drawRows(list,sel,row);
    static const char *help[totalRows]={
      "A friendly name shown only in Cemu.","The host name or IP of your SMB server.","The share name and optional folder path.",
      "Leave blank when the share allows guests.","The password for the selected account.","Usually optional on home networks.",
      "Reconnect this share when the launcher opens.","Validate the fields and connect to the share."
    };
    const SDL_FRect &rows=list.PanelRect();
    ui::Line({rows.x+30,rows.y+rows.h+14,rows.w-60,30},tr(help[sel]),18,ui::SOFT);
    const std::string address="smb://"+(edited.server.empty()?std::string("server"):edited.server)+"/"+
                              (edited.share.empty()?std::string("share"):sharedFolder());
    ui::Line({rows.x+30,rows.y+rows.h+44,rows.w-60,30},address,18,ui::BLUE,-1,true);
  });
  while(!done){
    if(!beginUiFrame()||railLeaving()) break;
    SDL_Event event; navRepeat();
    while(!done&&pollUiEvent(event)){
      const RowInput input=rowInput(event,list,totalRows,sel,row);
      if(input.kind==RowInput::Back) done=true;
      else if(input.kind==RowInput::Choose) activate();
    }
    g_page();
    drawPageHints({{"A",sel==saveRow?"Save":sel==fieldCount-1?"Change":"Edit"},{"B","Cancel"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
  return saved;
}

static void networkSharesScreen() {
  const SettingsPage open;
  int sel=0;
  auto shares=loadSmbSharesFromStore();
  const auto connect=[](const SwitchStorage::SmbShare &share){
    std::string error;
    if(!connectSmbInteractive(share,false,error)&&!error.empty()) modalMessageStatic("SMB connection failed",{error});
  };
  const auto row=[&](int index){
    ui::Row item;
    if(index==0){ item.label=uiText("Add SMB share"); item.icon=ui::Icon::Plus; return item; }
    const auto &share=shares[index-1];
    const bool mounted=SwitchStorage::IsSmbMounted(share.id);
    item.label=share.name+"  -  smb://"+share.server+"/"+share.share+(share.path.empty()?std::string{}:"/"+share.path);
    item.icon=ui::Icon::Network;
    item.kind=ui::Row::Opens;
    item.value=uiText(mounted?"Connected":share.autoMount?"Disconnected - auto":"Disconnected");
    if(mounted) item.valueColor=ui::GOOD;
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText("SMB network shares"),{},
        std::to_string(shares.size())+" "+uiText(shares.size()==1?"saved share":"saved shares"));
    list.Layout(panel,1+(int)shares.size(),{{0,""},{1,""}},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    bool rebuild=false;
    while(!rebuild&&pollUiEvent(event)){
      const RowInput input=rowInput(event,list,1+(int)shares.size(),sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind!=RowInput::Choose) continue;
      if(sel==0){
        if(shares.size()>=8){ toastStatic("Maximum of 8 SMB shares"); continue; }
        SwitchStorage::SmbShare share;
        if(editSmbShare(share,true)){
          shares.push_back(share); saveSmbShares(shares);
          connect(share);
          sel=(int)shares.size(); rebuild=true;
        }
        continue;
      }
      auto &share=shares[sel-1]; const bool mounted=SwitchStorage::IsSmbMounted(share.id);
      const char *actions[]={mounted?"Disconnect":"Connect","Edit","Toggle connect at startup","Remove"};
      const int action=dropdown(list.RowRect(sel),actions,4,-1,true);
      if(action==0){
        if(mounted) SwitchStorage::UnmountSmb(share.id);
        else connect(share);
        rebuild=true;
      } else if(action==1){
        SwitchStorage::SmbShare edited=share;
        if(editSmbShare(edited,false)){
          const bool reconnect=mounted||edited.autoMount;
          SwitchStorage::UnmountSmb(share.id); share=std::move(edited); saveSmbShares(shares);
          if(reconnect) connect(share);
          rebuild=true;
        }
      } else if(action==2){ share.autoMount=!share.autoMount; saveSmbShares(shares); rebuild=true; }
      else if(action==3&&confirmBoxStatic("Remove SMB share?",{share.name,"","Saved folders on this share will also be removed."},"Remove")){
        const std::string root=SwitchStorage::SmbRootPath(share.id); SwitchStorage::UnmountSmb(share.id);
        shares.erase(shares.begin()+sel-1); saveSmbShares(shares); removeSavedPathsBelow(root);
        sel=std::max(0,sel-1); rebuild=true;
      }
    }
    if(rebuild){ shares=loadSmbSharesFromStore(); sel=std::clamp(sel,0,(int)shares.size()); }
    g_page();
    drawPageHints({{"A","Select"},{"B","Back"}});
    SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

enum class BrowserMode { SelectFolder, SelectImage, Manage };
enum class BrowserItemKind { Use, Up, Paste, Favorite, Directory, File, Location, Smb, ManageSmb };
struct BrowserItem {
  std::string label,path;
  BrowserItemKind kind=BrowserItemKind::File;
  bool directory=false;
  std::string value,stableId;
  BrowserItem(std::string itemLabel,std::string itemPath,BrowserItemKind itemKind,
              bool itemDirectory,std::string itemValue={},std::string itemStableId={})
    : label(std::move(itemLabel)),path(std::move(itemPath)),kind(itemKind),
      directory(itemDirectory),value(std::move(itemValue)),stableId(std::move(itemStableId)) {}
};

static bool ensurePathMounted(const std::string &path) {
  for(const auto &share:loadSmbSharesFromStore()){
    std::string root=SwitchStorage::SmbRootPath(share.id);
    if(pathAtOrBelow(path,root)){
      if(SwitchStorage::IsSmbMounted(share.id)) return true;
      std::string error;
      if(connectSmbInteractive(share,false,error)) return true;
      if(!error.empty()) modalMessageStatic("SMB connection failed",{share.name,error});
      return false;
    }
  }
  return true;
}

static bool isUsbStoragePath(const std::string &path) {
  size_t colon=path.find(':');
  if(colon<4) return false;
  if(tolower((unsigned char)path[0])!='u'||tolower((unsigned char)path[1])!='m'||tolower((unsigned char)path[2])!='s') return false;
  for(size_t index=3;index<colon;index++) if(!isdigit((unsigned char)path[index])) return false;
  return true;
}

static bool hasConfiguredUsbSource(const std::vector<std::string> &paths) {
  return std::any_of(paths.begin(),paths.end(),[](const std::string &path){ return isUsbStoragePath(path); });
}

static std::vector<std::string> localGameSources(const std::vector<std::string> &paths) {
  std::vector<std::string> local;
  for(const std::string &path:paths)
    if(!isUsbStoragePath(path)&&!isUnresolvedUsbSource(path)&&path.rfind("cemusmb_",0)!=0)
      local.push_back(path);
  return local;
}

static bool hasConfiguredUsbBinding() {
  const int count=std::max(0,std::min(16,atoi(storeGet(g_global,"Wrapper/GamePathCount","1"))));
  for(int index=0;index<count;index++){
    const std::string key="Wrapper/GamePathStable"+std::to_string(index);
    if(storeGet(g_global,key.c_str(),"")[0]) return true;
  }
  return false;
}

static bool refreshConfiguredUsbSources(std::vector<std::string> &paths) {
  bool persistChanged=false;
  const auto records=resolvedGameSourceRecords(true,&persistChanged);
  std::vector<std::string> resolved;
  resolved.reserve(records.size());
  for(const auto &record:records) if(!record.runtimePath.empty()) resolved.push_back(record.runtimePath);
  const bool changed=resolved!=paths;
  paths=std::move(resolved);
  if(persistChanged){
    persistGameSourceRecords(records);
    storeSave(g_global,LAUNCHER_INI);
  }
  return changed;
}

static void renderUsbForwarderWait() {
  SDL_SetRenderDrawColor(g_ren,0,0,0,255);
  SDL_RenderClear(g_ren);
  SDL_RenderPresent(g_ren);
}

static void ensureSavedPathMountedAtStartup(const std::string &path) {
  auto shares=loadSmbSharesFromStore();
  bool changed=false;
  for(auto &share:shares){
    if(pathAtOrBelow(path,SwitchStorage::SmbRootPath(share.id))&&!share.autoMount){
      share.autoMount=true;
      changed=true;
    }
  }
  if(changed) saveSmbShares(shares);
}

static std::vector<BrowserItem> browserItems(const std::string &current,BrowserMode mode,bool &opened) {
  std::vector<BrowserItem> items; opened=true;
  if(current.empty()){
    SwitchStorage::InitializeUsb();
    items.push_back({uiText("SD card"),"sdmc:/",BrowserItemKind::Location,true});
    for(const auto &usb:SwitchStorage::ListUsbLocations()) items.push_back({usb.label,usb.path,BrowserItemKind::Location,true,"USB",usb.id});
    for(const auto &share:loadSmbSharesFromStore())
      items.push_back({share.name.empty()?share.share:share.name,SwitchStorage::SmbBrowsePath(share),BrowserItemKind::Smb,true,
                       uiText(SwitchStorage::IsSmbMounted(share.id)?"Connected":"Disconnected")});
    for(const auto &favorite:loadFavoriteFolders()) items.push_back({favorite,favorite,BrowserItemKind::Location,true,uiText("Pinned")});
    items.push_back({uiText("SMB network shares"),"",BrowserItemKind::ManageSmb,true});
    return items;
  }
  if(mode==BrowserMode::SelectFolder) items.push_back({uiText("Use this folder"),current,BrowserItemKind::Use,true});
  if(mode==BrowserMode::Manage&&!g_fileClipboard.path.empty())
    items.push_back({uiText("Paste here"),current,BrowserItemKind::Paste,true,
                     uiText(g_fileClipboard.move?"Move":"Copy")+" "+fileNameOf(g_fileClipboard.path)});
  if(mode==BrowserMode::Manage){
    auto favorites=loadFavoriteFolders();
    bool pinned=std::any_of(favorites.begin(),favorites.end(),[&](const std::string &path){ return pathIdentity(path)==pathIdentity(current); });
    items.push_back({uiText(pinned?"Unpin folder":"Pin folder"),current,BrowserItemKind::Favorite,true});
  }
  items.push_back({uiText("Parent folder"),parentFolder(current),BrowserItemKind::Up,true});
  DIR *dir=opendir(current.c_str());
  if(!dir){ opened=false; return items; }
  std::vector<BrowserItem> entries; struct dirent *entry;
  while((entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    std::string path=join(current,entry->d_name); bool directory=entry->d_type==DT_DIR;
    if(entry->d_type==DT_UNKNOWN){ struct stat st{}; if(stat(path.c_str(),&st)!=0) continue; directory=S_ISDIR(st.st_mode); }
    if(!directory&&mode==BrowserMode::SelectFolder) continue;
    if(!directory&&mode==BrowserMode::SelectImage){
      const size_t dot=path.find_last_of('.');std::string extension=dot==std::string::npos?std::string{}:path.substr(dot);
      std::transform(extension.begin(),extension.end(),extension.begin(),[](unsigned char value){return (char)std::tolower(value);});
      if(extension!=".png"&&extension!=".jpg"&&extension!=".jpeg"&&extension!=".webp"&&extension!=".bmp")continue;
    }
    entries.push_back({std::string(entry->d_name)+(directory?"/":""),path,directory?BrowserItemKind::Directory:BrowserItemKind::File,directory});
  }
  closedir(dir);
  std::sort(entries.begin(),entries.end(),[](const BrowserItem &left,const BrowserItem &right){
    if(left.directory!=right.directory) return left.directory>right.directory;
    return strcasecmp(left.label.c_str(),right.label.c_str())<0;
  });
  items.insert(items.end(),std::make_move_iterator(entries.begin()),std::make_move_iterator(entries.end()));
  return items;
}

static bool toggleFavorite(const std::string &path) {
  auto favorites=loadFavoriteFolders(); std::string identity=pathIdentity(path);
  auto iterator=std::find_if(favorites.begin(),favorites.end(),[&](const std::string &entry){ return pathIdentity(entry)==identity; });
  bool pinned=iterator==favorites.end();
  if(pinned){
    if(favorites.size()>=24){ toastStatic("Maximum of 24 pinned folders"); return false; }
    ensureSavedPathMountedAtStartup(path);
    favorites.push_back(normalizeLocationPath(path));
  }
  else favorites.erase(iterator);
  saveFavoriteFolders(favorites); toast(tr(pinned?"Folder pinned":"Folder unpinned")); return true;
}

static bool browserActionsAvailable(const BrowserItem &item,BrowserMode mode) {
  if(item.kind!=BrowserItemKind::Directory&&item.kind!=BrowserItemKind::File&&
     item.kind!=BrowserItemKind::Use) return false;
  return mode==BrowserMode::Manage||item.directory;
}

static bool browserActions(const BrowserItem &item,BrowserMode mode,const SDL_FRect &row) {
  if(!browserActionsAvailable(item,mode)) return false;
  std::vector<std::string> labels;
  const bool installable=mode==BrowserMode::Manage&&pathIsInstallable(item.path,item.directory);
  if(installable) labels.push_back("Install");
  if(mode==BrowserMode::Manage){ labels.insert(labels.end(),{"Copy","Move","Rename"}); }
  bool canPin=item.directory;
  bool pinned=false;
  if(canPin){
    auto favorites=loadFavoriteFolders();
    pinned=std::any_of(favorites.begin(),favorites.end(),[&](const std::string &path){ return pathIdentity(path)==pathIdentity(item.path); });
    labels.push_back(pinned?"Unpin folder":"Pin folder");
  }
  if(labels.empty()) return false;
  std::vector<const char*> choices; for(const auto &label:labels) choices.push_back(label.c_str());
  int action=dropdown(row,choices.data(),(int)choices.size(),-1,true);
  if(action<0) return false;
  if(installable&&action==0){
    installFromPath(item.path);
    return true;
  }
  const int manageBase=installable?1:0;
  if(mode==BrowserMode::Manage&&action==manageBase){ g_fileClipboard={item.path,false}; toastStatic("Copied to clipboard"); return false; }
  if(mode==BrowserMode::Manage&&action==manageBase+1){ g_fileClipboard={item.path,true}; toastStatic("Move queued"); return false; }
  if(mode==BrowserMode::Manage&&action==manageBase+2){
    char name[256]; std::string oldName=fileNameOf(item.path);
    if(!promptTextStatic("Rename",oldName.c_str(),name,sizeof(name))) return false;
    std::string newName=trim(name);
    if(!validEntryName(newName)){ modalMessageStatic("Invalid name",{"Names cannot contain /, \\, :, or control characters."}); return false; }
    std::string destination=join(parentFolder(item.path),newName); struct stat st{};
    if(lstat(destination.c_str(),&st)==0){ modalMessageStatic("Rename failed",{"An item with that name already exists."}); return false; }
    if(rename(item.path.c_str(),destination.c_str())!=0){ modalMessageStatic("Rename failed",{std::string(strerror(errno))}); return false; }
    replaceSavedPathPrefix(item.path,destination); toastStatic("Renamed"); return true;
  }
  if(canPin) return toggleFavorite(item.path);
  return false;
}

static std::string usbLocationForPath(const std::string &path) {
  if(path.empty()) return {};
  for(const auto &location:SwitchStorage::ListUsbLocations())
    if(pathAtOrBelow(path,normalizeLocationPath(location.path))) return location.id;
  return {};
}

static ui::Icon browserIcon(const BrowserItem &item) {
  switch(item.kind){
    case BrowserItemKind::Use: return ui::Icon::Check;
    case BrowserItemKind::Up: return ui::Icon::Back;
    case BrowserItemKind::Paste: return ui::Icon::File;
    case BrowserItemKind::Favorite: return ui::Icon::Star;
    case BrowserItemKind::Directory: return ui::Icon::Folder;
    case BrowserItemKind::Smb: case BrowserItemKind::ManageSmb: return ui::Icon::Network;
    case BrowserItemKind::Location:
      return !item.stableId.empty()?ui::Icon::Usb:filesystemRoot(item.path)?ui::Icon::Card:ui::Icon::Star;
    case BrowserItemKind::File: break;
  }
  return ui::Icon::File;
}

static std::string runFileBrowser(const std::string &start,BrowserMode mode) {
  const SettingsPage open;
  std::string current=normalizeLocationPath(start);
  if(!current.empty()&&!ensurePathMounted(current)) current.clear();
  int sel=0;
  std::vector<BrowserItem> items;
  const auto row=[&](int index){
    const BrowserItem &item=items[index];
    ui::Row result;
    result.label=item.label;
    result.value=item.value;
    result.icon=browserIcon(item);
    if(item.directory&&item.kind!=BrowserItemKind::Use&&item.kind!=BrowserItemKind::Paste&&
       item.kind!=BrowserItemKind::Favorite&&item.kind!=BrowserItemKind::Up) result.kind=ui::Row::Opens;
    return result;
  };
  ui::List list;
  const PageScope page([&]{
    const char *title=mode==BrowserMode::Manage?"File manager":
                      mode==BrowserMode::SelectImage?"Select local cover":"Select game folder";
    const SDL_FRect panel=drawPageFrame(uiText(title),{},current.empty()?uiText("Locations"):current);
    const auto entry=std::find_if(items.begin(),items.end(),[](const BrowserItem &item){
      return item.kind==BrowserItemKind::Directory||item.kind==BrowserItemKind::File; });
    std::vector<ui::List::Group> groups{{0,""}};
    if(entry!=items.end()&&entry!=items.begin()) groups.push_back({(int)(entry-items.begin()),""});
    list.Layout(panel,(int)items.size(),groups,true);
    drawRows(list,sel,row);
  });
  for(;;){
    bool opened=false; items=browserItems(current,mode,opened);
    if(!opened){ modalMessageStatic("Folder unavailable",{current,"","The device may be disconnected."}); current.clear(); sel=0; continue; }
    const int n=(int)items.size(); if(n==0){ current.clear(); continue; }
    sel=std::max(0,std::min(sel,n-1));
    list.Reset();
    bool rebuild=false;
    while(!rebuild){
      if(!beginUiFrame()||railLeaving()) return {};
      const bool canEject=mode==BrowserMode::Manage&&
        !usbLocationForPath(current.empty()?items[sel].path:current).empty();
      SDL_Event event; navRepeat();
      while(!rebuild&&pollUiEvent(event)){
        const RowInput input=rowInput(event,list,n,sel,row);
        if(railLeaving()) return {};
        if(input.kind==RowInput::Back){
          if(current.empty()) return {};
          current=parentFolder(current); sel=0; rebuild=true;
        } else if(input.kind==RowInput::Button){
          if(input.value==BTN_X){ if(browserActions(items[sel],mode,list.RowRect(sel))) rebuild=true; }
          else if(input.value==BTN_Y&&mode==BrowserMode::Manage&&!current.empty()&&!g_fileClipboard.path.empty()){ executePaste(current); rebuild=true; }
          else if(input.value==SDL_CONTROLLER_BUTTON_START&&mode==BrowserMode::Manage){
            std::string stableId=!items[sel].stableId.empty()?items[sel].stableId:usbLocationForPath(current.empty()?items[sel].path:current);
            if(stableId.empty()) continue;
            std::string label=items[sel].label;
            for(const auto &location:SwitchStorage::ListUsbLocations()) if(location.id==stableId){ label=location.label; break; }
            if(confirmBoxStatic("Safely eject USB drive?",{label,"Close files using this drive before ejecting."})){
              // A scanner can still own DIR/stat state for this filesystem.
              // Fence it before libusbhsfs unmounts the device, then request a
              // stable-ID reconciliation when returning to the library.
              stopGameScan();
              std::string error;
              if(SwitchStorage::SafelyEjectUsb(stableId,&error)){
                g_rescanAfterSettings=true;
                toastStatic("USB drive can now be removed"); current.clear(); sel=0; rebuild=true;
              } else modalMessageStatic("USB eject failed",{error});
            }
          }
        } else if(input.kind==RowInput::Choose){
          const BrowserItem item=items[sel];
          if(item.kind==BrowserItemKind::Use) return item.path;
          if(item.kind==BrowserItemKind::Paste){ executePaste(current); rebuild=true; }
          else if(item.kind==BrowserItemKind::Favorite){ toggleFavorite(current); rebuild=true; }
          else if(item.kind==BrowserItemKind::Up){ current=item.path; sel=0; rebuild=true; }
          else if(item.kind==BrowserItemKind::ManageSmb){ networkSharesScreen(); sel=0; rebuild=true; }
          else if(item.kind==BrowserItemKind::Directory){ current=item.path; sel=0; rebuild=true; }
          else if(item.kind==BrowserItemKind::File&&mode==BrowserMode::SelectImage) return item.path;
          else if(item.kind==BrowserItemKind::Location||item.kind==BrowserItemKind::Smb){
            if(ensurePathMounted(item.path)){ DIR *test=opendir(item.path.c_str()); if(test){ closedir(test); current=item.path; sel=0; rebuild=true; } else modalMessageStatic("Location unavailable",{item.path}); }
          }
        }
      }
      if(rebuild) break;
      g_page();
      std::vector<FootItem> hints;
      if(mode!=BrowserMode::Manage||items[sel].kind!=BrowserItemKind::File) hints.push_back({"A","Select"});
      if(browserActionsAvailable(items[sel],mode)) hints.push_back({"X",mode==BrowserMode::Manage?"Actions":"Pin"});
      if(mode==BrowserMode::Manage&&!current.empty()&&!g_fileClipboard.path.empty()) hints.push_back({"Y","Paste"});
      if(canEject) hints.push_back({"+","Eject"});
      hints.push_back({"B","Back"});
      drawPageHints(hints);
      SDL_RenderPresent(g_ren); waitForNextUiFrame();
    }
  }
}

static std::string browseFolder(const std::string &start) {
  return runFileBrowser(start,BrowserMode::SelectFolder);
}

static std::string browseCoverImage(const std::string &start) {
  return runFileBrowser(start,BrowserMode::SelectImage);
}

static void runFileManager() {
  runFileBrowser({},BrowserMode::Manage);
}

static bool folderIsExtractedTitle(const std::string &dir) {
  // a title, or a folder holding several (a game with its update and DLC)
  return !cemu_findTitleFolders(dir).empty();
}
static bool isCpuBoostOption([[maybe_unused]] const Opt &option) {
#ifdef __SWITCH2__
  return option.key && strcmp(option.key,CPU_BOOST_KEY)==0;
#else
  return false;
#endif
}

static int choiceIdx(const Opt &o) {
  const char *cur = iniGet(o.key, o.def);
  for (int i=0;i<o.nch;i++) if (!strcmp(o.ch[i].val, cur)) return i;
  return -1;
}

static bool switchLabelIsOn(std::string_view label) { return label=="On" || label=="Enabled"; }
static bool switchLabelIsOff(std::string_view label) { return label=="Off" || label=="Disabled"; }
// Looks at the choices before they're translated, so that Off / Auto / On and others keep their value.
static bool isSwitchOption(const Opt &option) {
  if(option.type!=OT_CHOICE || option.nch!=2 || choiceIdx(option)<0) return false;
  const char *first = option.ch[0].label, *second = option.ch[1].label;
  return (switchLabelIsOff(first) && switchLabelIsOn(second)) || (switchLabelIsOn(first) && switchLabelIsOff(second));
}

static std::string rangeText(const Opt &option,int value) {
  if(!strcmp(option.key,"AudioDelay")) return std::to_string(value*12)+" ms";
  if(!strcmp(option.key,"in_deadzone")||!strcmp(option.key,"Wrapper/MakoScalerSharpness")) return std::to_string(value)+"%";
  return std::to_string(value);
}

static std::string choiceText(const Opt &o,int index) {
  const Choice &choice=o.ch[index];
  if(!strcmp(o.key,"console_language")&&!strcmp(choice.val,"-1")) return uiText("Auto")+" ("+tr(g_systemLanguageName)+")";
  // The launcher's languages are shown by their own names.
  return !strcmp(o.key,"Wrapper/Language")&&index?std::string(choice.label):uiText(choice.label);
}

static std::string optValue(const Opt &o) {
  if(o.type==OT_CHOICE){
    const int index=choiceIdx(o);
    return index>=0?choiceText(o,index):std::string(iniGet(o.key,o.def));
  }
  if(o.type==OT_RANGE) return rangeText(o,atoi(iniGet(o.key,o.def)));
  if(o.type==OT_STATUS)
    return o.key&&!strcmp(o.key,"cpu-cores")?std::to_string(allowedCpuCores())+" / 4":uiText(lsfgDllInstalled()?"Installed":"Missing");
  return {};
}
static void optAdjust(const Opt &o, int dir) {
  if (o.type==OT_CHOICE){ int i=choiceIdx(o); if(i<0)i=0; i=(i+dir+o.nch)%o.nch; iniSet(o.key,o.ch[i].val); }
  else if (o.type==OT_RANGE){ int v=atoi(iniGet(o.key,o.def))+dir*o.step; if(v<o.lo)v=o.lo; if(v>o.hi)v=o.hi; char b[24]; snprintf(b,sizeof(b),"%d",v); iniSet(o.key,b); }
}

static bool canResetOption(const Opt &option) {
  return option.key&&option.def&&option.type!=OT_ACTION&&option.type!=OT_STATUS;
}

static ui::Row optionRow(const Opt &o,bool enabled=true) {
  ui::Row row;
  row.label=tr(o.label);
  row.enabled=enabled;
  if(isSwitchOption(o)){
    row.kind=ui::Row::Toggle;
    row.on=switchLabelIsOn(o.ch[choiceIdx(o)].label);
    return row;
  }
  row.value=optValue(o);
  if(o.type==OT_ACTION) row.kind=ui::Row::Opens;
  else if(o.type!=OT_STATUS) row.kind=ui::Row::Stepped;
  else {
    const bool ok=o.key&&!strcmp(o.key,"cpu-cores")?allowedCpuCores()>=4:lsfgDllInstalled();
    row.valueColor=ok?ui::GOOD:ui::WARNING;
  }
  return row;
}

static std::vector<FootItem> optionHints(const Opt &option,bool enabled=true) {
  std::vector<FootItem> hints;
  if(enabled&&option.type!=OT_STATUS) hints.push_back({"A",option.type==OT_ACTION?"Open":isSwitchOption(option)?"Change":"Select"});
  hints.push_back({"X","Info"});
  if(canResetOption(option)) hints.push_back({"Y","Reset"});
  hints.push_back({"B","Back"});
  return hints;
}

static bool resetOption(const Opt &option) {
  if(!canResetOption(option)) return false;
  if(g_active==&g_global) storeSet(g_global,option.key,option.def);
  else storeRemove(*g_active,option.key);
  return true;
}

static bool optVisible(int screen,const Opt &option) {
  if(screen!=SCR_FRAMEGEN||!option.key) return true;
  const bool isFixed=!strcmp(iniGet("Wrapper/LSFGMode","adaptive"),"fixed");
  if(!strcmp(option.key,"Wrapper/LSFGMultiplier")) return isFixed;
  if(!strcmp(option.key,"Wrapper/LSFGTargetFps")) return !isFixed;
  return true;
}

static bool optionEnabled(int screen,const Opt &option) {
  if(option.type==OT_STATUS) return true;
  const bool nativeVulkan=!strcmp(iniGet("Wrapper/Renderer",LAUNCHER_DEFAULT_RENDERER),"vk");
  const bool nativeDeko=!strcmp(iniGet("Wrapper/Renderer",LAUNCHER_DEFAULT_RENDERER),"deko3d");
  if(!nativeVulkan && !nativeDeko && screen==SCR_FRAMEGEN) return false;
  if(!nativeVulkan && option.key && !strcmp(option.key,"vkAccurateBarriers")) return false;
  if(screen==SCR_FRAMEGEN&&option.key){
    if(!strcmp(option.key,"Wrapper/LSFGMode")||!strcmp(option.key,"Wrapper/LSFGMultiplier")||
       !strcmp(option.key,"Wrapper/LSFGTargetFps")||!strcmp(option.key,"Wrapper/LSFGFlowScale")||
       !strcmp(option.key,"Wrapper/LSFGPerformance")||!strcmp(option.key,"Wrapper/LSFGFp16")||
       !strcmp(option.key,"Wrapper/LSFG120Hz"))
      return !strcmp(iniGet("Wrapper/LSFGEnabled","false"),"true")&&lsfgDllInstalled();
    if(!strcmp(option.key,"Wrapper/MakoScalerSharpness"))
      return !strcmp(iniGet("Wrapper/MakoScaler","false"),"true");
  }
  return true;
}

static void showHelpCard(const StaticDialogText &section,const StaticDialogText &title,const StaticDialogText &kind,
                         const StaticDialogText &description,const std::string &current,
                         const StaticDialogText &scope) {
  constexpr float inset=28;
  const float width=ui::PopupWidth(800),lineHeight=ui::LineHeight(20);
  std::string metadata=section.value;
  for(const std::string *part:{&kind.value,&scope.value}) if(!part->empty()&&*part!=section.value) metadata+="  -  "+*part;
  const auto lines=ui::Wrap(description.value,width-inset*2,20);
  const int shown=std::min(11,(int)lines.size()),last=(int)lines.size()-shown;
  const float height=118+shown*lineHeight+(current.empty()?0:42)+20;
  int top=0;
  for(;;){
    if(!beginUiFrame()) return;
    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      int touchX=0,touchY=0;
      const TouchKind touch=touchFeed(event,&touchX,&touchY);
      if(touch==TOUCH_TAP) return;
      if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN) top+=(touch==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps;
      if(event.type==SDL_CONTROLLERBUTTONDOWN){
        const int button=event.cbutton.button;
        if(button==BTN_CONFIRM||button==BTN_CANCEL||button==BTN_X) return;
        if(button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) top++;
        if(button==SDL_CONTROLLER_BUTTON_DPAD_UP) top--;
      }
      top=std::clamp(top,0,last);
    }
    g_page();
    const SDL_FRect box=ui::Popup(width,height);
    ui::Line({box.x+inset,box.y+22,width-inset*2,40},title.value,25,ui::INK,-1,true,true);
    ui::Line({box.x+inset,box.y+62,width-inset*2,26},metadata,17,ui::BLUE,-1,true);
    for(int line=0;line<shown;line++)
      ui::Line({box.x+inset,box.y+102+line*lineHeight,width-inset*2,lineHeight},lines[top+line],20,ui::SOFT);
    if(last){
      const float track=shown*lineHeight,thumb=std::max(24.f,track*shown/lines.size());
      ui::Round({box.x+box.w-14,box.y+104+(track-thumb)*top/last,4,thumb},2,ui::ACCENT);
    }
    if(!current.empty())
      ui::Line({box.x+inset,box.y+height-56,width-inset*2,30},uiText("Current: ")+current,20,ui::INK,-1,true);
    drawFooterHints({{"B","Back"}});
    SDL_RenderPresent(g_ren);
    waitForNextUiFrame();
  }
}

static void showOptionHelp(const StaticDialogText &section,const Opt &option,const StaticDialogText &scope) {
  const SettingHelpInfo help=settingHelpFor(option);
  const std::string current=isSwitchOption(option)?uiText(optionRow(option).on?"On":"Off"):optValue(option);
  showHelpCard(section,uiText(option.label),uiText(help.kind),uiText(help.text.c_str()),current,scope);
}

static const char *settingsScreenDescription(int screen) {
  switch(screen){
    case SCR_CPU: return "Controls Cemu's CPU execution mode, emulated timer rate, and hardware video decoding. Compatibility overrides should normally be applied per game.";
    case SCR_GRAPHICS: return "Controls presentation, shader compilation, image scaling, and how the Wii U TV and GamePad screens are arranged.";
    case SCR_FRAMEGEN: return "Configures LSFG frame generation (Adaptive / Fixed 2x-4x) and independent open-source MAKO post-processing (Spatial Scaler and SMAA) for Vulkan and " DEKO3D_NAME ".";
    case SCR_AUDIO: return "Controls the Wii U TV and GamePad audio streams, their volume, and the balance between output latency and stability.";
    case SCR_OVERLAY: return "Controls Cemu's in-game FPS and shader-compilation status displays and where the performance overlay appears.";
    case SCR_INPUT: return "Selects the emulated Wii U controller, local player count, rumble, stick dead zone, press-to-bind controller mappings, and Cemu's virtual USB portals for Skylanders, Disney Infinity, and LEGO Dimensions.";
    default: return "Opens this group of Cemu settings.";
  }
}

// A list that drops down from a row.
static int dropdown(const SDL_FRect &row,const char *const *labels,int count,int current,bool localizeChoices) {
  constexpr float itemHeight=44,padding=10,textInset=18,markSpace=34;
  constexpr int textSize=20,maxVisible=8;
  const auto label=[&](int index){ return localizeChoices?tr(labels[index]):labels[index]; };
  float widest=0;
  for(int index=0;index<count;++index) widest=std::max(widest,ui::TextWidth(label(index),textSize));
  SDL_FRect box{};
  box.w=std::ceil(std::clamp(widest+(textInset+padding)*2+markSpace,240.f,row.w*.75f));
  box.x=row.x+row.w-box.w;
  const float bottom=SH-ui::FOOTER_HEIGHT-12,spaceBelow=bottom-(row.y+row.h),spaceAbove=row.y-16;
  const float wanted=std::min(count,maxVisible)*itemHeight+padding*2;
  const bool below=spaceBelow>=wanted||spaceBelow>=spaceAbove;
  const int visible=std::clamp((int)(((below?spaceBelow:spaceAbove)-padding*2)/itemHeight),1,std::min(count,maxVisible));
  box.h=visible*itemHeight+padding*2;
  box.y=below?row.y+row.h+4:row.y-box.h-4;
  int selection=std::clamp(current,0,count-1);
  int top=std::clamp(selection-visible/2,0,std::max(0,count-visible));
  while(beginUiFrame()){
    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      int x=0,y=0;
      const TouchKind touch=touchFeed(event,&x,&y);
      if(touchScrollList(touch,selection,top,count,visible)) continue;
      if(touch==TOUCH_TAP){
        const SDL_FRect list{box.x,box.y+padding,box.w,visible*itemHeight};
        return ui::Contains(list,(float)x,(float)y)?top+(int)((y-list.y)/itemHeight):-1;
      }
      if(event.type==SDL_CONTROLLERBUTTONDOWN){
        switch(event.cbutton.button){
          case SDL_CONTROLLER_BUTTON_DPAD_UP: selection=(selection+count-1)%count; break;
          case SDL_CONTROLLER_BUTTON_DPAD_DOWN: selection=(selection+1)%count; break;
          case BTN_CONFIRM: return selection;
          case BTN_CANCEL: return -1;
        }
      }
      if(selection<top) top=selection;
      if(selection>=top+visible) top=selection-visible+1;
    }
    g_page();
    fillRect(0,0,SW,SH,{0,0,0,100});
    ui::Shadow(box,20);
    ui::Round(box,20,ui::POPUP);
    for(int index=top;index<top+visible;++index){
      const SDL_FRect item{box.x+padding,box.y+padding+(index-top)*itemHeight,box.w-padding*2,itemHeight};
      const bool selected=index==selection;
      if(selected) ui::Round(item,12,ui::INK);
      ui::Line({item.x+textInset,item.y,item.w-textInset*2-markSpace,item.h},label(index),textSize,selected?ui::ON_INK:ui::INK,-1,selected);
      if(index==current) ui::Symbol(ui::Icon::Check,item.x+item.w-26,item.y+item.h/2,26,selected?ui::ON_INK:ui::ACCENT);
    }
    if(count>visible){
      const float track=visible*itemHeight,thumb=std::max(24.f,track*visible/count);
      ui::Round({box.x+box.w-7,box.y+padding+(track-thumb)*top/(count-visible),4,thumb},2,ui::ACCENT);
    }
    drawFooterHints({{"A","Select"},{"B","Back"}});
    SDL_RenderPresent(g_ren);
    waitForNextUiFrame();
  }
  return -1;
}

static void optChoosePopup(const Opt &o,const SDL_FRect &row) {
  std::vector<std::string> texts;
  for(int i=0;i<o.nch;i++) texts.push_back(choiceText(o,i));
  std::vector<const char*> labels;
  for(const std::string &text:texts) labels.push_back(text.c_str());
  const int idx=dropdown(row,labels.data(),o.nch,choiceIdx(o));
  if(idx>=0) iniSet(o.key,o.ch[idx].val);
}

// A slider for an option with a range of values.
static void optRangePopup(const Opt &o) {
  int value=std::clamp(atoi(iniGet(o.key,o.def)),o.lo,o.hi);
  const int large=std::max(o.step,(o.hi-o.lo)/10/o.step*o.step);
  constexpr float height=300,inset=40;
  const float width=ui::PopupWidth(800);
  const SDL_FRect box=ui::PopupRect(width,height);
  const float trackX=box.x+inset,trackW=width-inset*2,trackY=box.y+148,buttonW=(trackW-12)/2;
  const SDL_FRect cancel{trackX,box.y+height-82,buttonW,56},apply{trackX+buttonW+12,cancel.y,buttonW,56};
  const auto at=[&](float x){
    const float part=std::clamp((x-trackX)/trackW,0.f,1.f)*(o.hi-o.lo);
    return std::clamp(o.lo+(int)std::lround(part/o.step)*o.step,o.lo,o.hi);
  };
  const auto save=[&]{ iniSet(o.key,std::to_string(value).c_str()); };
  bool dragging=false;
  while(beginUiFrame()){
    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      if(event.type==SDL_FINGERDOWN||event.type==SDL_FINGERMOTION||event.type==SDL_FINGERUP){
        const float x=event.tfinger.x*SW,y=event.tfinger.y*SH;
        if(event.type==SDL_FINGERDOWN) dragging=x>=trackX-30&&x<=trackX+trackW+30&&std::fabs(y-trackY)<=36;
        if(dragging) value=at(x);
        const bool released=event.type==SDL_FINGERUP;
        const bool applied=released&&!dragging&&ui::Contains(apply,x,y),cancelled=released&&!dragging&&ui::Contains(cancel,x,y);
        if(released) dragging=false;
        touchFeed(event,nullptr,nullptr);
        if(applied) save();
        if(applied||cancelled) return;
        continue;
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(event.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: value-=o.step; break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: value+=o.step; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: value-=large; break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP: case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: value+=large; break;
        case BTN_Y: value=atoi(o.def); break;
        case BTN_CONFIRM: save(); return;
        case BTN_CANCEL: return;
      }
      value=std::clamp(value,o.lo,o.hi);
    }
    g_page();
    ui::Popup(width,height);
    const std::string current=rangeText(o,value);
    const float valueWidth=std::min(ui::TextWidth(current,30)+2,trackW/2);
    ui::Line({trackX,box.y+26,trackW-valueWidth-20,44},tr(o.label),25,ui::INK,-1,true,true);
    ui::Line({trackX+trackW-valueWidth,box.y+26,valueWidth,44},current,30,ui::ACCENT,1);
    ui::Line({trackX,trackY-56,trackW,28},rangeText(o,o.lo),17,ui::SOFT);
    ui::Line({trackX,trackY-56,trackW,28},rangeText(o,o.hi),17,ui::SOFT,1);
    const float position=(float)(value-o.lo)/std::max(1,o.hi-o.lo);
    ui::Progress({trackX,trackY-5,trackW,10},position);
    ui::Round({trackX+position*trackW-15,trackY-15,30,30},15,ui::INK);
    ui::Button(cancel,tr("Cancel"),false);
    ui::Button(apply,tr("Apply"),true);
    drawFooterHints({{"A","Apply"},{"Y","Reset"},{"B","Cancel"}});
    SDL_RenderPresent(g_ren);
    waitForNextUiFrame();
  }
}

// What A does to an option.
static void optActivate(const Opt &o,const SDL_FRect &row) {
  if(o.type==OT_CHOICE&&o.nch>2) optChoosePopup(o,row);
  else if(o.type==OT_RANGE) optRangePopup(o);
  else optAdjust(o,1);
}

static const char *mappingTokenForButton(Uint8 button) {
  switch (button) {
    case SDL_CONTROLLER_BUTTON_B: return "A";
    case SDL_CONTROLLER_BUTTON_A: return "B";
    case SDL_CONTROLLER_BUTTON_Y: return "X";
    case SDL_CONTROLLER_BUTTON_X: return "Y";
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return "L";
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "R";
    case SDL_CONTROLLER_BUTTON_START: return "PLUS";
    case SDL_CONTROLLER_BUTTON_BACK: return "MINUS";
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return "DUP";
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return "DDOWN";
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return "DLEFT";
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return "DRIGHT";
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return "LCLICK";
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return "RCLICK";
    default: return nullptr;
  }
}

static const char *mappingTokenLabel(const char *token) {
  if (!strcmp(token,"PLUS")) return "Plus";
  if (!strcmp(token,"MINUS")) return "Minus";
  if (!strcmp(token,"DUP")) return "D-Pad Up";
  if (!strcmp(token,"DDOWN")) return "D-Pad Down";
  if (!strcmp(token,"DLEFT")) return "D-Pad Left";
  if (!strcmp(token,"DRIGHT")) return "D-Pad Right";
  if (!strcmp(token,"LCLICK")) return "L-Stick click";
  if (!strcmp(token,"RCLICK")) return "R-Stick click";
  if (!strcmp(token,"NONE")) return "Unmapped";
  return token;
}

static bool mappingInputHeld() {
  if (!g_pad || !SDL_GameControllerGetAttached(g_pad)) return false;
  SDL_GameControllerUpdate();
  for (int button=0; button<SDL_CONTROLLER_BUTTON_MAX; button++)
    if (SDL_GameControllerGetButton(g_pad,(SDL_GameControllerButton)button)) return true;
  return SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_TRIGGERLEFT)>12000 ||
         SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_TRIGGERRIGHT)>12000;
}

static void renderMappingPrompt(const InputMapping &mapping,int index,bool releasing,const std::string &status) {
  g_page();
  const SDL_FRect box=ui::Popup(ui::PopupWidth(760),232);
  const float x=box.x+28,width=box.w-56;
  char step[64]; snprintf(step,sizeof(step),tr("Control %d of %d"),index+1,(int)std::size(C_inputMappings));
  ui::Line({x,box.y+24,width,26},step,17,ui::SOFT,0);
  ui::Line({x,box.y+54,width,44},tr(mapping.label),27,ui::INK,0,true,true);
  ui::Line({x,box.y+116,width,32},tr(releasing?"Release the current button":"Press the button or trigger to assign"),21,ui::SOFT,0,true);
  const std::string current=uiText("Current: ")+tr(mappingTokenLabel(iniGet(mapping.key,mapping.def)));
  ui::Line({x,box.y+168,width,30},status.empty()?current:status,20,status.empty()?ui::SOFT:ui::BLUE,0,true);
  drawFooterHints({{"+","Hold to clear"},{"-","Hold to cancel"}});
  SDL_RenderPresent(g_ren);
}

static bool captureMappingInput(const InputMapping &mapping,int index,std::string &token) {
  // A tap on a hint does at once what holding its button does.
  SDL_FRect clear{},cancel{};
  const auto render=[&](bool releasing,const std::string &status){
    renderMappingPrompt(mapping,index,releasing,status);
    clear=g_footHits[0].first; cancel=g_footHits[1].first;
    g_footHits.clear();
    waitForNextUiFrame();
  };
  while (mappingInputHeld()) {
    if (!beginUiFrame()) return false;
    SDL_Event event; while (pollUiEvent(event)) { int x=0,y=0; if(touchFeed(event,&x,&y)==TOUCH_TAP&&ui::Contains(cancel,(float)x,(float)y)) return false; }
    render(true,{});
  }
  int heldSpecial=-1;
  Uint32 heldSince=0;
  for (;;) {
    if (!beginUiFrame()) return false;
    SDL_Event event;
    while (pollUiEvent(event)) {
      int x=0,y=0;
      if (touchFeed(event,&x,&y)==TOUCH_TAP) {
        if (ui::Contains(clear,(float)x,(float)y)) { token="NONE"; return true; }
        if (ui::Contains(cancel,(float)x,(float)y)) return false;
      }
      if (!g_pad || !SDL_GameControllerGetAttached(g_pad)) return false;
      if (event.type==SDL_CONTROLLERBUTTONDOWN) {
        const char *captured=mappingTokenForButton(event.cbutton.button);
        if (!captured) continue;
        if (event.cbutton.button==SDL_CONTROLLER_BUTTON_START || event.cbutton.button==SDL_CONTROLLER_BUTTON_BACK) {
          heldSpecial=event.cbutton.button;
          heldSince=SDL_GetTicks();
        } else {
          token=captured;
          return true;
        }
      } else if (event.type==SDL_CONTROLLERBUTTONUP && event.cbutton.button==heldSpecial) {
        token=mappingTokenForButton((Uint8)heldSpecial);
        return true;
      } else if (event.type==SDL_CONTROLLERAXISMOTION && event.caxis.value>16000) {
        if (event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERLEFT) { token="ZL"; return true; }
        if (event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERRIGHT) { token="ZR"; return true; }
      }
    }
    const Uint32 heldFor=heldSpecial<0?0:SDL_GetTicks()-heldSince;
    if (heldFor>=800) {
      if (heldSpecial==SDL_CONTROLLER_BUTTON_START) { token="NONE"; return true; }
      return false;
    }
    std::string status;
    if (heldSpecial==SDL_CONTROLLER_BUTTON_START) status=uiText("Keep holding Plus to clear");
    if (heldSpecial==SDL_CONTROLLER_BUTTON_BACK) status=uiText("Keep holding Minus to cancel");
    render(false,status);
  }
}

static void runInputMappingScreen() {
  const int count=(int)std::size(C_inputMappings);
  static int sel=0;
  const SettingsPage open;
  ui::List list;
  const auto row=[&](int index){
    const InputMapping &mapping=C_inputMappings[index];
    ui::Row item;
    item.label=tr(mapping.label);
    item.value=tr(mappingTokenLabel(iniGet(mapping.key,mapping.def)));
    item.kind=ui::Row::Opens;
    return item;
  };
  const PageScope page([&]{
    list.Layout(drawPageFrame(uiText("Control mapping")),count,{},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for (;;) {
    if (!beginUiFrame()||railLeaving()) return;
    SDL_Event event;
    navRepeat();
    while (pollUiEvent(event)) {
      const RowInput input=rowInput(event,list,count,sel,row);
      const InputMapping &mapping=C_inputMappings[sel];
      if (input.kind==RowInput::Back) return;
      if (input.kind==RowInput::Button&&input.value==BTN_Y) {
        iniSet(mapping.key,mapping.def);
        toastStatic("Setting reset to default");
      } else if (input.kind==RowInput::Choose) {
        std::string token;
        if (!g_pad || !SDL_GameControllerGetAttached(g_pad)) modalMessageStatic("Control mapping", {"No controller is connected."});
        else if (captureMappingInput(mapping,sel,token)) {
          iniSet(mapping.key,token.c_str());
          toastStatic("Control assigned");
        }
      }
    }
    g_page();
    drawPageHints({{"A","Assign"},{"Y","Reset"},{"B","Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static int s_setSel[2][SCR_COUNT]{};
static void runSettings(int scr, const char *ctx) {
  Screen S=g_screens[scr];
  const bool perGame=g_active!=&g_global;
  // The CPU boost is the same for every game, and has a group of its own.
  std::vector<ui::List::Group> groups;
  if(isCpuBoostOption(S.opts[0])){
    if(perGame){ ++S.opts; --S.n; }
    else groups={{0,""},{1,""}};
  }
  int &sel=s_setSel[perGame][scr];
  std::vector<int> visible;
  const auto rebuildVisible=[&]{
    const char *prevKey=(sel>=0&&sel<(int)visible.size())?S.opts[visible[sel]].key:nullptr;
    visible.clear();
    for(int i=0;i<S.n;++i)
      if(optVisible(scr,S.opts[i])) visible.push_back(i);
    if(visible.empty()){ sel=0; return; }
    if(prevKey){
      for(int i=0;i<(int)visible.size();++i)
        if(S.opts[visible[i]].key&&!strcmp(S.opts[visible[i]].key,prevKey)){ sel=i; return; }
    }
    if(sel<0) sel=0;
    if(sel>=(int)visible.size()) sel=(int)visible.size()-1;
  };
  rebuildVisible();
  const SettingsPage open;
  ui::List list;
  const auto row=[&](int index){
    const Opt &o=S.opts[visible[index]];
    return optionRow(o,optionEnabled(scr,o));
  };
  const PageScope page([&]{
    list.Layout(drawPageFrame(tr(S.title)),(int)visible.size(),groups,true);
    drawRows(list,sel,row);
  });
  const auto checkFrameGeneration=[&](const Opt &option){
    if(scr!=SCR_FRAMEGEN||!option.key||strcmp(option.key,"Wrapper/LSFGEnabled")||
       strcmp(iniGet(option.key,option.def),"true")||lsfgDllInstalled()) return;
    iniSet(option.key,"false");
    modalMessageStatic("LSFG is not ready", {
      "Lossless.dll was not found.",
      "Copy it to sdmc:/config/lsfg/Lossless.dll",
      "then enable LSFG again."
    });
  };
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event e;
    navRepeat();
    while(pollUiEvent(e)){
      const RowInput input=rowInput(e,list,(int)visible.size(),sel,row);
      if(input.kind==RowInput::Back) return;
      if(visible.empty()||sel<0||sel>=(int)visible.size()) continue;
      const Opt o=S.opts[visible[sel]];
      if(input.kind==RowInput::Step){ optAdjust(o,input.value); checkFrameGeneration(o); rebuildVisible(); }
      else if(input.kind==RowInput::Choose){
        if(o.type==OT_ACTION){ runInputMappingScreen(); if(railLeaving()) return; }
        else { optActivate(o,list.RowRect(sel)); checkFrameGeneration(o); rebuildVisible(); }
      }
      else if(input.kind==RowInput::Button&&input.value==BTN_X)
        showOptionHelp(uiText(S.title),o,uiText(ctx&&*ctx?"Per-game setting":"Global setting"));
      else if(input.kind==RowInput::Button&&input.value==BTN_Y&&resetOption(o)){
        rebuildVisible();
        toastStatic("Setting reset to default");
      }
    }
    g_page();
    if(!visible.empty()&&sel>=0&&sel<(int)visible.size())
      drawPageHints(optionHints(S.opts[visible[sel]],optionEnabled(scr,S.opts[visible[sel]])));
    drawFadeIn();
    SDL_RenderPresent(g_ren);
    waitForNextUiFrame();
  }
}

// The one setting that isn't on a page of options.
static void consoleLanguageScreen() {
  int sel=0;
  const SettingsPage open;
  ui::List list;
  const auto row=[](int){ return optionRow(O_console_language); };
  const PageScope page([&]{
    list.Layout(drawPageFrame(uiText("Console language")),1,{},true);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,1,sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind==RowInput::Step) optAdjust(O_console_language,input.value);
      else if(input.kind==RowInput::Choose) optActivate(O_console_language,list.RowRect(0));
      else if(input.kind==RowInput::Button&&input.value==BTN_X) showOptionHelp("Settings",O_console_language,"Global setting");
      else if(input.kind==RowInput::Button&&input.value==BTN_Y&&resetOption(O_console_language)) toastStatic("Setting reset to default");
    }
    g_page();
    drawPageHints(optionHints(O_console_language));
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static std::string launcherUpdateStatusText() {
  const LauncherUpdateSnapshot snapshot=LauncherUpdate_GetSnapshot();
  switch(snapshot.state){
    case LauncherUpdateState::Checking: return uiText("Checking...");
    case LauncherUpdateState::UpdateAvailable: return snapshot.release.tag+" - "+uiText("Update available");
    case LauncherUpdateState::UpToDate: return uiText("Up to date");
    case LauncherUpdateState::Downloading: {
      const uint64_t total=snapshot.total?snapshot.total:snapshot.release.assetSize;
      const uint64_t percent=total?std::min<uint64_t>(100,snapshot.downloaded*100/total):0;
      return uiText("Downloading")+" "+std::to_string(percent)+"%";
    }
    case LauncherUpdateState::ReadyToInstall: return uiText("Ready to install");
    case LauncherUpdateState::Installing: return uiText("Installing...");
    case LauncherUpdateState::Installed: return uiText("Ready to exit");
    case LauncherUpdateState::Cancelled: return uiText("Cancelled");
    case LauncherUpdateState::Error: return uiText("Check failed");
    case LauncherUpdateState::Idle: break;
  }
  return uiText("Installed")+" "+installedReleaseTag();
}

static std::string steamGridDbKey(){
  return trim(storeGet(g_global,"Wrapper/SteamGridDBKey",""));
}

static bool promptAndSaveSteamGridDbKey(const char *header,bool allowEmpty){
  const std::string current=steamGridDbKey();
  char value[256];
  if(!promptTextMode(header,current.c_str(),value,sizeof(value),true,allowEmpty,
                     tr("Used for cover and shortcut artwork downloads."),
                     tr(allowEmpty?"Leave blank to remove the saved key":"Enter a valid key to continue")))
    return false;
  const std::string normalized=trim(value);
  if(!allowEmpty&&normalized.empty()) return false;
  storeSet(g_global,"Wrapper/SteamGridDBKey",normalized.c_str());
  storeSave(g_global,LAUNCHER_INI);
  return true;
}

// A tap on the Check for Updates button arrives as this made-up controller button.
static constexpr int UPDATE_BUTTON_TAP=SDL_CONTROLLER_BUTTON_MAX;

static void launcherSettingsScreen() {
  static int sel=0;
  const int optionCount=(int)(sizeof(S_launcher)/sizeof(Opt));
  // Check for Updates is a button below the rows.
  const int apiKeyRow=optionCount,updateRow=optionCount+1,count=optionCount+2;
  auto applyChange=[&](){
    const std::string previousLanguage(LauncherLocalization::Preference());
    LauncherLocalization::Initialize(storeGet(g_global,"Wrapper/Language","system"));
    if(!loadLauncherFonts()){
      LauncherLocalization::Initialize(previousLanguage);
      storeSet(g_global,"Wrapper/Language",previousLanguage.c_str());
      (void)loadLauncherFonts();
      toastStatic("Could not load the selected language font");
    }
    applyLauncherAppearance();
    uiAudioSetEnabled(strcmp(storeGet(g_global,"Wrapper/UiSounds","true"),"false")!=0);
#if defined(__SWITCH2__)
    applyJoyConMouseSetting();
#endif
  };
  auto finish=[&](){ storeSave(g_global,LAUNCHER_INI); };
  const auto apiKeyState=[]{ return uiText(steamGridDbKey().empty()?"Not configured":"Configured"); };
  const SettingsPage open;
  ui::List list;
  const auto row=[&](int index){
    if(index<optionCount) return optionRow(S_launcher[index]);
    ui::Row item;
    item.label=tr(index==apiKeyRow?"SteamGridDB API key":"Check for Updates");
    item.value=index==apiKeyRow?apiKeyState():launcherUpdateStatusText();
    item.kind=ui::Row::Opens;
    return item;
  };
  SDL_FRect button{};
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText("Launcher"));
    constexpr float buttonHeight=58,statusHeight=34;
    list.Layout({panel.x,panel.y,panel.w,panel.h-buttonHeight-statusHeight-20},apiKeyRow+1);
    drawRows(list,sel,row);
    const SDL_FRect &rows=list.PanelRect();
    const float width=std::min(500.f,panel.w-40);
    button={panel.x+(panel.w-width)/2,rows.y+rows.h+20,width,buttonHeight};
    const bool selected=sel==updateRow&&!(g_rail&&g_rail->focused);
    ui::Round(button,14,ui::TILE);
    ui::Button(button,tr("Check for Updates"),selected);
    ui::Line({panel.x,button.y+buttonHeight+6,panel.w,statusHeight-6},launcherUpdateStatusText(),17,selected?ui::INK:ui::SOFT,0);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()){ finish(); return; }
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,count,sel,row);
      if(input.kind==RowInput::Back){ finish(); return; }
      const bool onOption=sel<optionCount;
      if(input.kind==RowInput::Button&&input.value==UPDATE_BUTTON_TAP){
        sel=updateRow;
        uiAudioPlay(UiSound::Confirm);
        runUpdateScreen();
      }
      else if(input.kind==RowInput::Step){ optAdjust(S_launcher[sel],input.value); applyChange(); }
      else if(input.kind==RowInput::Choose){
        if(sel==updateRow) runUpdateScreen();
        else if(sel==apiKeyRow){
          if(promptAndSaveSteamGridDbKey(tr("SteamGridDB API key"),true))
            toast(tr(steamGridDbKey().empty()?"SteamGridDB API key removed":"SteamGridDB API key updated"));
        }
        else { optActivate(S_launcher[sel],list.RowRect(sel)); applyChange(); }
      } else if(input.kind==RowInput::Button&&input.value==BTN_Y){
        if(onOption){ resetOption(S_launcher[sel]); applyChange(); }
        else if(sel==apiKeyRow) storeSet(g_global,"Wrapper/SteamGridDBKey","");
        else continue;
        toastStatic("Setting reset to default");
      } else if(input.kind==RowInput::Button&&input.value==BTN_X){
        if(onOption) showOptionHelp("Launcher",S_launcher[sel],"Launcher setting");
        else if(sel==apiKeyRow)
          showHelpCard("Launcher","SteamGridDB API key","Online artwork",
                       "Stores the personal SteamGridDB API key used to search and download cover or HOME shortcut artwork. Leave it blank to remove the saved key.",
                       apiKeyState(),"Launcher setting");
        else
          showHelpCard("Launcher","Check for Updates","Launcher updates",
                       "Checks the latest published Cemu-nx release, displays its notes, verifies the downloaded NRO, and safely replaces this launcher.",
                       launcherUpdateStatusText(),"Launcher action");
      }
    }
    g_page();
    if(sel<optionCount) drawPageHints(optionHints(S_launcher[sel]));
    else if(sel==apiKeyRow) drawPageHints({{"A","Edit"},{"X","Info"},{"Y","Reset"},{"B","Back"}});
    else drawPageHints({{"A","Open"},{"X","Info"},{"B","Back"}});
    g_footHits.push_back({button,UPDATE_BUTTON_TAP});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}
static std::string g_installProgressHeader;
static void installProgress(int pct) {
  drawStatus(g_installProgressHeader.empty()?uiText("Installing title..."):g_installProgressHeader,"",pct/100.0,std::to_string(pct)+"%");
  drawLauncherMark();
  SDL_RenderPresent(g_ren);
}
static bool pathIsInstallable(const std::string &path, bool directory) {
  return directory && folderIsExtractedTitle(path);
}

static const char *titleIdKindName(uint64_t titleId) {
  const uint32_t high = (uint32_t)(titleId >> 32);
  return high == 0x0005000E ? "update" : high == 0x0005000C ? "DLC" : "game";
}

static void installFromPath(const std::string &picked) {
  struct Pending { std::string folder; uint64_t titleId; };
  std::vector<Pending> pending;
  for (const auto &folder : cemu_findTitleFolders(picked))
    if (const uint64_t titleId = cemu_peekTitleId(folder)) pending.push_back({folder, titleId});
  if (pending.empty()) { modalMessageStatic("Not installable", {"No code/app.xml with a Wii U title id here."}); return; }
  // base games first, then updates, then DLC
  auto rank = [](uint64_t titleId) {
    const uint32_t high = (uint32_t)(titleId >> 32);
    return high == 0x0005000E ? 1 : high == 0x0005000C ? 2 : 0;
  };
  std::stable_sort(pending.begin(), pending.end(), [&](const Pending &a, const Pending &b) { return rank(a.titleId) < rank(b.titleId); });

  if (pending.size() == 1) {
    char detail[80];
    snprintf(detail, sizeof(detail), "%016llx", (unsigned long long)pending[0].titleId);
    if (!confirmBoxStatic("Install this title?",
                          {fileNameOf(pending[0].folder), std::string("Type: ") + titleIdKindName(pending[0].titleId),
                           std::string("Title id: ") + detail, "", "It will be installed to mlc01."}))
      return;
  } else {
    std::vector<std::string> lines{fileNameOf(picked)};
    for (size_t i = 0; i < pending.size(); ++i) {
      if (i == 6) { lines.push_back("..."); break; }
      char detail[160];
      snprintf(detail, sizeof(detail), "%s  %016llx  %s", titleIdKindName(pending[i].titleId),
               (unsigned long long)pending[i].titleId, fileNameOf(pending[i].folder).c_str());
      lines.push_back(detail);
    }
    lines.push_back("");
    lines.push_back(std::string(LauncherLocalization::Translate("They will be installed to mlc01.")));
    const std::string title(LauncherLocalization::Translate("Install these titles?"));
    if (!confirmBox(title.c_str(), lines)) return;
  }

  int installed = 0;
  std::string msg, firstError;
  for (size_t i = 0; i < pending.size(); ++i) {
    if (pending.size() > 1) {
      char header[96];
      snprintf(header, sizeof(header), LauncherLocalization::Translate("Installing %d of %d...").data(), (int)i + 1, (int)pending.size());
      g_installProgressHeader = header;
    }
    if (cemu_installTitle(pending[i].folder, std::string(DATA_DIR)+"/mlc01", installProgress, msg) == 0) ++installed;
    else if (firstError.empty()) firstError = fileNameOf(pending[i].folder) + ": " + msg;
  }
  g_installProgressHeader.clear();
  if (!firstError.empty()) {
    char summary[96];
    snprintf(summary, sizeof(summary), LauncherLocalization::Translate("%d of %d installed.").data(), installed, (int)pending.size());
    const std::string title(LauncherLocalization::Translate("Install failed"));
    modalMessage(title.c_str(), {firstError, "", summary});
  } else if (pending.size() == 1) {
    toast(msg.c_str());
  } else {
    char summary[96];
    snprintf(summary, sizeof(summary), LauncherLocalization::Translate("Installed %d titles").data(), installed);
    toast(summary);
  }
  if (installed > 0) { ensureDefaultGameSource(); g_rescanAfterSettings = true; }
}

static void ensureDefaultGameSource() {
  auto sources=loadGameSources();
  std::string identity=pathIdentity(DEF_GAMEDIR);
  if(std::none_of(sources.begin(),sources.end(),[&](const std::string &path){ return pathIdentity(path)==identity; })){
    sources.push_back(DEF_GAMEDIR); saveGameSources(sources); g_rescanAfterSettings=true;
  }
}

static void gameSourcesScreen() {
  int sel=0;
  const SettingsPage open;
  auto sources=loadGameSources();
  const auto row=[&](int index){
    ui::Row item;
    if(index==0){ item.label=uiText("Add game folder"); item.icon=ui::Icon::Plus; }
    else { item.label=sources[index-1]; item.icon=ui::Icon::Folder; item.kind=ui::Row::Opens; }
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText("Game folders"),{},uiText("All folders are scanned and passed to Cemu"));
    list.Layout(panel,1+(int)sources.size(),{{0,""},{1,""}},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    bool rebuild=false;
    while(!rebuild&&pollUiEvent(event)){
      const RowInput input=rowInput(event,list,1+(int)sources.size(),sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind!=RowInput::Choose) continue;
      if(sel==0){
        if(sources.size()>=16){ toastStatic("Maximum of 16 game folders"); continue; }
        std::string selected=browseFolder({});
        if(!selected.empty()){
          std::string identity=pathIdentity(selected);
          if(std::any_of(sources.begin(),sources.end(),[&](const std::string &path){ return pathIdentity(path)==identity; })){
            toastStatic("Folder already added");
          } else { ensureSavedPathMountedAtStartup(selected); sources.push_back(selected); saveGameSources(sources); g_rescanAfterSettings=true; sel=(int)sources.size(); }
          rebuild=true;
        }
      } else {
        const char *actions[]={"Change folder","Move up","Move down","Remove"};
        const int action=dropdown(list.RowRect(sel),actions,4,-1,true); const size_t index=(size_t)(sel-1);
        if(action==0){
          std::string selected=browseFolder(sources[index]);
          if(!selected.empty()){
            std::string identity=pathIdentity(selected); bool duplicate=false;
            for(size_t i=0;i<sources.size();i++) if(i!=index&&pathIdentity(sources[i])==identity) duplicate=true;
            if(duplicate){ toastStatic("Folder already added"); }
            else { ensureSavedPathMountedAtStartup(selected); sources[index]=selected; saveGameSources(sources); g_rescanAfterSettings=true; }
            rebuild=true;
          }
        } else if(action==1&&index>0){ std::swap(sources[index],sources[index-1]); saveGameSources(sources); sel--; g_rescanAfterSettings=true; rebuild=true; }
        else if(action==2&&index+1<sources.size()){ std::swap(sources[index],sources[index+1]); saveGameSources(sources); sel++; g_rescanAfterSettings=true; rebuild=true; }
        else if(action==3&&confirmBoxStatic("Remove game folder?",{sources[index],"","No files will be deleted."},"Remove")){
          sources.erase(sources.begin()+index); saveGameSources(sources); sel=std::max(0,sel-1); g_rescanAfterSettings=true; rebuild=true;
        }
      }
    }
    if(rebuild){ sources=loadGameSources(); sel=std::clamp(sel,0,(int)sources.size()); }
    g_page();
    drawPageHints({{"A","Select"},{"B","Back"}});
    SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static const char *installedKindName(CemuInstalledKind kind) {
  switch (kind) {
    case CemuInstalledKind::Base: return "Base game";
    case CemuInstalledKind::Update: return "Update";
    case CemuInstalledKind::Dlc: return "DLC";
  }
  return "Content";
}

static std::string installedSizeText(uint64_t bytes) {
  char text[32];
  if (bytes >= 1024ull * 1024 * 1024)
    snprintf(text, sizeof(text), "%.2f GiB", bytes / (1024.0 * 1024 * 1024));
  else if (bytes >= 1024ull * 1024)
    snprintf(text, sizeof(text), "%.1f MiB", bytes / (1024.0 * 1024));
  else if (bytes >= 1024)
    snprintf(text, sizeof(text), "%.1f KiB", bytes / 1024.0);
  else
    snprintf(text, sizeof(text), "%llu B", (unsigned long long)bytes);
  return text;
}

static bool installedContentScreen(uint64_t baseTitleFilter = 0) {
  const std::string mlcRoot = std::string(DATA_DIR) + "/mlc01";
  bool baseDeleted = false;
  int sel = 0;
  const SettingsPage open;
  std::vector<CemuInstalledComponent> components;
  // The updates and DLC of a game are in a group.
  std::vector<ui::List::Group> groups;
  const auto scan = [&] {
    components = cemu_scanInstalledComponents(mlcRoot, true);
    if (baseTitleFilter)
      components.erase(std::remove_if(components.begin(), components.end(),
        [&](const auto &component) { return component.baseTitleId != baseTitleFilter; }),
        components.end());
    groups.clear();
    for (size_t index = 0; index < components.size(); index++)
      if (!index || components[index].baseTitleId != components[index - 1].baseTitleId) groups.push_back({(int)index, ""});
    sel = std::clamp(sel, 0, std::max(0, (int)components.size() - 1));
  };
  const auto titleIdText = [](uint64_t titleId) {
    char text[32];
    snprintf(text, sizeof(text), "%016llX", (unsigned long long)titleId);
    return std::string(text);
  };
  const auto nameText = [](const CemuInstalledComponent &component) {
    return component.name.empty() ? uiText("Unnamed Wii U title") : component.name;
  };
  const auto row = [&](int index) {
    static const ui::Icon icons[] = {ui::Icon::Disc, ui::Icon::Download, ui::Icon::Plus};
    const auto &component = components[index];
    ui::Row item;
    item.label = nameText(component);
    item.value = uiText(installedKindName(component.kind)) + "  -  " + titleIdText(component.titleId) + "  -  " + installedSizeText(component.sizeBytes);
    item.icon = icons[(int)component.kind];
    item.kind = ui::Row::Opens;
    if (!component.metadataValid) item.valueColor = ui::ORANGE;
    return item;
  };
  ui::List list;
  const PageScope page([&] {
    const SDL_FRect panel = drawPageFrame(uiText(baseTitleFilter ? "Installed game content" : "Installed content"), {},
                                          uiText("Base games, updates, and DLC"));
    if (components.empty()) {
      drawPageNote(panel, uiText(baseTitleFilter ? "No installed content for this game" : "No installed content found"));
      return;
    }
    list.Layout(panel, (int)components.size(), groups, g_rail != nullptr);
    drawRows(list, sel, row);
  });
  scan();
  beginScreenFx();
  for (;;) {
    if (!beginUiFrame() || railLeaving()) return baseDeleted;
    SDL_Event event; navRepeat();
    while (pollUiEvent(event)) {
      const RowInput input = rowInput(event, list, (int)components.size(), sel, row);
      if (input.kind == RowInput::Back) return baseDeleted;
      if (input.kind != RowInput::Choose) continue;
      const auto component = components[sel];
      const char *actions[] = {"View details", "Delete installed component"};
      const int action = dropdown(list.RowRect(sel), actions, 2, -1, true);
      const std::string identity = uiText(installedKindName(component.kind)) + "  -  " + titleIdText(component.titleId);
      if (action == 0) {
        modalMessageStatic("Installed component", {
          nameText(component),
          identity,
          installedSizeText(component.sizeBytes),
          component.path,
          uiText(component.metadataValid ? "Metadata verified" : "Metadata missing or does not match the title ID")
        });
      } else if (action == 1 && confirmBoxStatic("Delete this content?", {
                   nameText(component),
                   identity,
                   component.path,
                   "",
                   "Only this installed component will be deleted.",
                   "Saved data is not deleted. This cannot be undone."
                 }, "Delete")) {
        std::string error;
        if (!cemu_removeInstalledComponent(mlcRoot, component.titleId, error)) {
          modalMessageStatic("Delete failed", {error, "Saved data was not touched."});
        } else {
          baseDeleted = baseDeleted || component.kind == CemuInstalledKind::Base;
          g_rescanAfterSettings = true;
          toastStatic("Installed component deleted");
          scan();
        }
      }
    }
    g_page();
    if (components.empty()) drawPageHints({{"B", "Back"}});
    else drawPageHints({{"A", "Select"}, {"B", "Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static void libraryStorageScreen() {
  static int sel=0;
  constexpr int rowCount=7;
  const SettingsPage open;
  size_t installedCount=0,folderCount=0;
  std::vector<SwitchStorage::SmbShare> shares;
  const auto refresh=[&]{
    installedCount=cemu_scanInstalledComponents(std::string(DATA_DIR)+"/mlc01").size();
    folderCount=loadSavedGameSourceRecords().size();
    shares=loadSmbSharesFromStore();
  };
  refresh();
  const auto row=[&](int index){
    static const char *labels[rowCount]={"Game folders","File manager","SMB network shares","Download covers","Installed content","Graphics packs","Shader packs"};
    static const ui::Icon icons[rowCount]={ui::Icon::Folder,ui::Icon::File,ui::Icon::Network,ui::Icon::Download,ui::Icon::Disc,ui::Icon::Wrench,ui::Icon::Save};
    ui::Row item;
    item.label=tr(labels[index]); item.icon=icons[index]; item.kind=ui::Row::Opens;
    const auto counted=[](size_t count,const char *one,const char *many){ return std::to_string(count)+" "+uiText(count==1?one:many); };
    if(index==0) item.value=counted(folderCount,"folder","folders");
    else if(index==1) item.value=tr("SD / USB / SMB");
    else if(index==2){
      const auto mounted=std::count_if(shares.begin(),shares.end(),[](const auto &share){ return SwitchStorage::IsSmbMounted(share.id); });
      item.value=std::to_string(mounted)+" / "+std::to_string(shares.size());
    }
    else if(index==3) item.value="SteamGridDB";
    else if(index==4) item.value=counted(installedCount,"component","components");
    else item.value=tr("browse / download");
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    list.Layout(drawPageFrame(uiText("Library & storage")),rowCount,{},true);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,rowCount,sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind==RowInput::Choose){
        if(sel==0) gameSourcesScreen();
        else if(sel==1) runFileManager();
        else if(sel==2) networkSharesScreen();
        else if(sel==3) downloadAllCovers();
        else if(sel==4) installedContentScreen();
        else if(sel==5) gfxPackScreen(0);
        else shaderPacksScreen();
        if(railLeaving()) return;
        refresh();
      } else if(input.kind==RowInput::Button&&input.value==BTN_X){
        if(sel==3)
          showHelpCard("Library & storage","Download covers","Library artwork",
                       "Downloads missing covers and Classic backgrounds from SteamGridDB. Existing local artwork is kept.",
                       "","Launcher action");
        else if(sel==6)
          showHelpCard("Library & storage","Shader packs","Shader cache download",
                       "Downloads and installs transferable shaders and Vulkan pipelines. Shaders are compiled for your renderer when the game first loads.",
                       "","Shader pack");
      }
    }
    g_page();
    if(sel==3||sel==6) drawPageHints({{"A",sel==3?"Select":"Open"},{"X","Info"},{"B","Back"}});
    else drawPageHints({{"A","Open"},{"B","Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

struct ImportedOnlineAccount {
  uint32_t persistentId{};
  std::string label;
};

static bool parsePersistentId(const char *name, uint32_t &persistentId) {
  if (!name || strlen(name) != 8)
    return false;
  uint32_t value = 0;
  for (int i = 0; i < 8; i++) {
    const char c = name[i];
    const int digit = c >= '0' && c <= '9' ? c - '0' :
                      c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                      c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (digit < 0)
      return false;
    value = (value << 4) | (uint32_t)digit;
  }
  if (value < 0x80000001)
    return false;
  persistentId = value;
  return true;
}

static std::string readAccountLabel(const std::string &path) {
  FILE *file = fopen(path.c_str(), "rb");
  if (!file)
    return {};
  char buffer[65537];
  const size_t size = fread(buffer, 1, sizeof(buffer) - 1, file);
  const bool complete = !ferror(file) && feof(file);
  fclose(file);
  if (!complete)
    return {};
  buffer[size] = 0;
  for (const char *key : {"AccountId=", "MiiName="}) {
    const char *value = strstr(buffer, key);
    if (!value)
      continue;
    value += strlen(key);
    const char *end = strpbrk(value, "\r\n");
    const size_t length = std::min<size_t>(end ? (size_t)(end - value) : strlen(value), 32);
    std::string result(value, length);
    if (!result.empty() && std::all_of(result.begin(), result.end(),
        [](unsigned char c) { return c >= 0x20 && c < 0x7f; }))
      return result;
  }
  return {};
}

static std::vector<ImportedOnlineAccount> scanOnlineAccounts() {
  const std::string root = std::string(DATA_DIR) + "/mlc01/usr/save/system/act";
  std::vector<ImportedOnlineAccount> accounts;
  DIR *dir = opendir(root.c_str());
  if (!dir)
    return accounts;
  while (dirent *entry = readdir(dir)) {
    uint32_t persistentId = 0;
    if (!parsePersistentId(entry->d_name, persistentId))
      continue;
    const std::string folder = root + "/" + entry->d_name;
    const std::string accountFile = folder + "/account.dat";
    struct stat folderStat{}, fileStat{};
    if (lstat(folder.c_str(), &folderStat) != 0 || !S_ISDIR(folderStat.st_mode) ||
        S_ISLNK(folderStat.st_mode) || lstat(accountFile.c_str(), &fileStat) != 0 ||
        !S_ISREG(fileStat.st_mode) || S_ISLNK(fileStat.st_mode))
      continue;
    accounts.push_back({persistentId, readAccountLabel(accountFile)});
  }
  closedir(dir);
  std::sort(accounts.begin(), accounts.end(), [](const auto &left, const auto &right) {
    return left.persistentId < right.persistentId;
  });
  return accounts;
}

static const char *credentialState(const std::string &path, off_t expectedSize) {
  struct stat st{};
  if (lstat(path.c_str(), &st) != 0)
    return "Missing";
  return S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode) && st.st_size == expectedSize
           ? "Ready" : "Invalid";
}

static bool directoryHasFiles(const std::string &path) {
  DIR *dir = opendir(path.c_str());
  if (!dir)
    return false;
  bool found = false;
  while (dirent *entry = readdir(dir)) {
    if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
      continue;
    struct stat st{};
    const std::string child = path + "/" + entry->d_name;
    if (lstat(child.c_str(), &st) == 0 && S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) {
      found = true;
      break;
    }
  }
  closedir(dir);
  return found;
}

static void onlineSettingsScreen() {
  static const char *serviceNames[] = {"Offline", "Nintendo", "Pretendo", "Custom"};
  constexpr int rowCount = 2;
  auto accounts = scanOnlineAccounts();
  uint32_t persistentId = 0x80000001;
  int service = 0, sel = 0;
  const bool readable = cemu_readAccountSelection(SETTINGS_XML, persistentId, service);
  const auto accountIndex = [&]() {
    for (size_t i = 0; i < accounts.size(); i++)
      if (accounts[i].persistentId == persistentId) return (int)i;
    return -1;
  };
  const auto accountText = [](const ImportedOnlineAccount &account) {
    char id[16]; snprintf(id, sizeof(id), "%08X", account.persistentId);
    return account.label.empty() ? std::string(id) : account.label + "  (" + id + ")";
  };
  const auto row = [&](int index) {
    const int selected = accountIndex();
    ui::Row item;
    item.kind = ui::Row::Opens;
    item.label = tr(index ? "Service" : "Account");
    if (index) item.value = uiText(selected >= 0 ? serviceNames[service] : "Select an account");
    else if (selected >= 0) item.value = accountText(accounts[selected]);
    else if (accounts.empty()) item.value = uiText("None imported");
    else {
      char text[64]; snprintf(text, sizeof(text), "%08X (%s)", persistentId, tr("account.dat missing"));
      item.value = text;
    }
    return item;
  };
  const std::string certificates = std::string(DATA_DIR) + "/mlc01/sys/title/0005001b/10054000/content";
  const std::string networkServices = std::string(DATA_DIR) + "/network_services.xml";
  const auto customService = [&] {
    struct stat st{};
    return lstat(networkServices.c_str(), &st) == 0 && S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode);
  };
  const auto credential = [&](int index) {
    static const char *labels[] = {"Selected account.dat", "otp.bin (1024 bytes)", "seeprom.bin (512 bytes)", "Wii U certificate store", "Custom service XML"};
    const char *state = "Missing";
    if (index == 0 && accountIndex() >= 0) state = "Ready";
    else if (index == 1) state = credentialState(std::string(DATA_DIR) + "/otp.bin", 1024);
    else if (index == 2) state = credentialState(std::string(DATA_DIR) + "/seeprom.bin", 512);
    else if (index == 3) state = directoryHasFiles(certificates + "/ccerts") && directoryHasFiles(certificates + "/scerts") ? "Ready" : "Missing / incomplete";
    else if (index == 4 && customService()) state = "Ready";
    ui::Row item;
    item.label = tr(labels[index]);
    item.value = tr(state);
    item.valueColor = strcmp(state, "Ready") ? ui::WARNING : ui::GOOD;
    return item;
  };
  const auto save = [&] {
    if (cemu_writeAccountSelection(SETTINGS_XML, persistentId, service)) return true;
    modalMessageStatic("Settings not saved", {"settings.xml could not be updated safely."});
    return false;
  };
  const SettingsPage open;
  ui::List list, credentials;
  const PageScope page([&] {
    const SDL_FRect panel = drawPageFrame(uiText("Online & accounts"));
    if (!readable) {
      drawPageNote(panel, uiText("settings.xml could not be read safely."));
      return;
    }
    list.Layout(panel, rowCount);
    drawRows(list, sel, row);
    const float top = panel.y + list.PanelRect().h + 18;
    credentials.Layout({panel.x, top, panel.w, panel.y + panel.h - top}, 5, {{0, tr("Credential readiness")}});
    credentials.Draw(-1, credential);
    const SDL_FRect &below = credentials.PanelRect();
    ui::Wrapped(panel.x + 30, below.y + below.h + 14, panel.w - 60,
                tr("Selecting a service does not create credentials or guarantee server access."), 18, 2, ui::SOFT, 0);
  });
  for (;;) {
    if (!beginUiFrame() || railLeaving()) return;
    SDL_Event event; navRepeat();
    while (pollUiEvent(event)) {
      const RowInput input = rowInput(event, list, readable ? rowCount : 0, sel, row);
      if (input.kind == RowInput::Back) return;
      if (input.kind != RowInput::Choose) continue;
      const int selected = accountIndex();
      if (sel == 0 && accounts.empty()) {
        modalMessageStatic("No imported accounts", {
          "Copy an existing Wii U account.dat into:",
          std::string(DATA_DIR) + "/mlc01/usr/save/system/act/<persistent-id>/"
        });
      } else if (sel == 0) {
        std::vector<std::string> labels;
        std::vector<const char *> pointers;
        for (const auto &account : accounts) labels.push_back(accountText(account));
        for (const auto &label : labels) pointers.push_back(label.c_str());
        const int choice = dropdown(list.RowRect(0), pointers.data(), (int)pointers.size(), selected);
        if (choice < 0) continue;
        persistentId = accounts[choice].persistentId;
        cemu_readAccountService(SETTINGS_XML, persistentId, service);
        save();
      } else if (selected < 0) {
        modalMessageStatic("Select an account first", {"Online services require an imported account.dat."});
      } else {
        const int choice = dropdown(list.RowRect(1), serviceNames, 4, service, true);
        if (choice < 0) continue;
        service = choice;
        if (save() && service == 3 && !customService())
          modalMessageStatic("Custom service needs configuration", {
            "Add network_services.xml to the Cemu directory.",
            "The service remains offline until that file is present."
          });
      }
    }
    g_page();
    if (readable) drawPageHints({{"A", "Change"}, {"B", "Back"}});
    else drawPageHints({{"B", "Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static void runSettingsRoot(const char *ctx) {
  struct Page { ui::Icon icon; const char *label; std::function<void()> open; std::function<void()> info; };
  const bool global=!(ctx&&*ctx);
  std::vector<Page> pages;
  const auto add=[&](int screen){
    static const ui::Icon icons[SCR_COUNT]={ui::Icon::System,ui::Icon::Display,ui::Icon::Frames,ui::Icon::Sound,ui::Icon::Info,ui::Icon::Pad};
    pages.push_back({icons[screen],g_screens[screen].title,[=]{ runSettings(screen,ctx); },[=]{
      showHelpCard(uiText(global?"Settings":"Game settings"),uiText(g_screens[screen].title),"Settings category",
                   uiText(settingsScreenDescription(screen)),"",uiText(global?"Global settings":"Per-game overrides"));
    }});
  };
  if(global){
    pages.push_back({ui::Icon::Brush,"Launcher",launcherSettingsScreen,[]{
      showHelpCard("Settings","Launcher","Launcher appearance",
                   "Changes the SDL launcher's theme, library grid, labels, animations, sounds, artwork service, and update behavior.",
                   "","Settings category"); }});
    pages.push_back({ui::Icon::Folder,"Library & storage",libraryStorageScreen,[]{
      showHelpCard("Settings","Library & storage","Game and file management",
                   "Manages game folders, local or removable storage, installed Wii U content, files, and SMB network shares used by the launcher.",
                   "","Settings category"); }});
    pages.push_back({ui::Icon::Network,"Online & accounts",onlineSettingsScreen,[]{
      showHelpCard("Settings","Online & accounts","Wii U network services",
                   "Selects offline, Nintendo, Pretendo, or custom network services and imports the account files Cemu needs for online play.",
                   "","Settings category"); }});
    for(int screen:{SCR_FRAMEGEN,SCR_CPU,SCR_GRAPHICS,SCR_AUDIO,SCR_OVERLAY,SCR_INPUT}) add(screen);
    pages.push_back({ui::Icon::Home,"Console language",consoleLanguageScreen,[]{
      showOptionHelp("Settings",O_console_language,"Global setting"); }});
  } else for(int screen:{SCR_FRAMEGEN,SCR_CPU,SCR_GRAPHICS,SCR_AUDIO,SCR_OVERLAY,SCR_INPUT}) add(screen);
  static int savedSelection[2]={};
  int &saved=savedSelection[global?0:1];
  Rail rail;
  for(const Page &page:pages) rail.categories.push_back({page.icon,page.label});
  rail.detail=global?"Global settings":ctx;
  rail.selected=std::clamp(saved,0,(int)pages.size()-1);
  rail.info=[&](int index){ pages[index].info(); };
  beginScreenFx();
  g_rail=&rail;
  while(!g_exitRequested){
    rail.jump=-1;
    pages[rail.selected].open();
    if(rail.jump<0||rail.left) break;
    rail.selected=rail.jump;
  }
  saved=rail.selected;
  g_rail=nullptr;
  beginScreenFx();
}

static void toast(const char *msg) {
  g_toastMessage=msg?msg:"";
  g_toastUntil=SDL_GetTicks()+1800;
  wakeUiFromWorker(0x544f4153);
}

static void drawToastOverlay() {
  if(g_toastMessage.empty()) return;
  if(SDL_TICKS_PASSED(SDL_GetTicks(),g_toastUntil)){ g_toastMessage.clear(); return; }
  const float width=std::min(SW-160.f,ui::TextWidth(g_toastMessage,20)+64);
  const SDL_FRect box{(SW-width)/2,SH-ui::FOOTER_HEIGHT-74,width,56};
  ui::Shadow(box,28);
  ui::Round(box,28,ui::POPUP);
  ui::Line({box.x+32,box.y,box.w-62,box.h},g_toastMessage,20,ui::INK,0,true);
}

static void drawPopupPage(){
  if(g_page) g_page();
  else { clearUiBackground(); fillRect(0,0,SW,SH,{6,11,21,110}); }
}

// Lines are joined, with an empty one for a gap.
static std::string joinLines(const std::vector<std::string> &lines){
  std::string text;
  for(const std::string &line:lines) text+=(text.empty()?"":"\n")+line;
  while(!text.empty()&&text.back()=='\n') text.pop_back();
  return text;
}

static void modalMessage(const char *title, const std::vector<std::string> &lines) {
  constexpr float inset=28;
  const float width=ui::PopupWidth(800);
  const std::string heading=title?title:"";
  const auto text=ui::Wrap(joinLines(lines),width-inset*2,20);
  const int visible=std::min(12,(int)text.size()),last=(int)text.size()-visible;
  const float lineHeight=ui::LineHeight(20)+2;
  int top=0;
  for (;;) {
    if (!beginUiFrame()) return;
    SDL_Event e;
    navRepeat();
    while (pollUiEvent(e)) {
      pumpStick(e);
      int tx=0,ty=0;
      const TouchKind touch=touchFeed(e,&tx,&ty);
      if(touch==TOUCH_TAP) return;
      if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN) top+=(touch==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps;
      if (e.type == SDL_CONTROLLERBUTTONDOWN) {
        if(e.cbutton.button == BTN_CONFIRM || e.cbutton.button == BTN_CANCEL) return;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) top++;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP) top--;
      }
      top=std::clamp(top,0,last);
    }
    drawPopupPage();
    const SDL_FRect box=ui::Popup(width,92+visible*lineHeight+20);
    ui::Line({box.x+inset,box.y+22,box.w-inset*2,40},heading,25,ui::INK,-1,true,true);
    for(int line=0;line<visible;line++)
      ui::Line({box.x+inset,box.y+78+line*lineHeight,box.w-inset*2,lineHeight},text[top+line],20,ui::SOFT);
    if(last){
      const float track=visible*lineHeight,thumb=std::max(24.f,track*visible/text.size());
      ui::Round({box.x+box.w-14,box.y+80+(track-thumb)*top/last,4,thumb},2,ui::ACCENT);
    }
    drawFooterHints({{"A","Continue"}});
    SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static bool confirmBox(const char *title, const std::vector<std::string> &lines,const char *danger) {
  constexpr float inset=26,buttonHeight=56;
  const float width=ui::PopupWidth(620),buttonWidth=(width-inset*2-12)/2;
  const std::string heading=title?title:"";
  const auto text=ui::Wrap(joinLines(lines),width-inset*2,20);
  const int count=std::min(11,(int)text.size());
  const float lineHeight=ui::LineHeight(20)+2,height=92+count*lineHeight+18+buttonHeight+inset;
  const SDL_FRect box=ui::PopupRect(width,height);
  const SDL_FRect no{box.x+inset,box.y+height-buttonHeight-inset,buttonWidth,buttonHeight};
  const SDL_FRect yes{no.x+buttonWidth+12,no.y,buttonWidth,buttonHeight};
  bool choice=danger==nullptr;
  for(;;){
    if (!beginUiFrame()) return false;
    SDL_Event e;
    navRepeat();
    while(pollUiEvent(e)){
      pumpStick(e);
      int tx=0,ty=0;
      if(touchFeed(e,&tx,&ty)==TOUCH_TAP){
        if(ui::Contains(yes,(float)tx,(float)ty)) return true;
        if(ui::Contains(no,(float)tx,(float)ty)) return false;
      }
      if(e.type==SDL_CONTROLLERBUTTONDOWN){
        if(e.cbutton.button==BTN_CONFIRM) return choice;
        if(e.cbutton.button==BTN_CANCEL) return false;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_LEFT) choice=false;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT) choice=true;
      }
    }
    drawPopupPage();
    ui::Popup(width,height);
    ui::Line({box.x+inset,box.y+22,width-inset*2,40},heading,25,ui::INK,-1,true,true);
    for(int line=0;line<count;line++)
      ui::Line({box.x+inset,box.y+78+line*lineHeight,width-inset*2,lineHeight},text[line],20,ui::SOFT);
    ui::Button(no,tr(danger?"Cancel":"No"),!choice);
    ui::Button(yes,tr(danger?danger:"Yes"),choice,danger?ui::RED:ui::INK);
    drawFooterHints({{"A","Select"},{"B","Back"}});
    SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static std::string installedReleaseTag() {
  const std::string built=LauncherUpdate_BuiltReleaseTag();
#if defined(CEMU_SWITCH_UPDATE_TEST)
  return built;
#else
  const std::string stored=storeGet(g_global,INSTALLED_RELEASE_TAG_KEY,"");
  if(stored.empty()) return built;
  return LauncherUpdate_IsNewer(stored,built)?stored:built;
#endif
}

static std::string cleanReleaseNotes(const std::string &notes) {
  std::string text;
  for(char value:notes) if(value!='\r') text+=value=='\t'||((unsigned char)value<0x20&&value!='\n')?' ':value;
  while(!text.empty()&&(text.back()=='\n'||text.back()==' ')) text.pop_back();
  return text;
}

static void requestLauncherExitAfterUpdate() {
  g_exitRequested=true;
}

static void runUpdateScreen() {
  if(!g_griddbReady){
    modalMessageStatic("Update check unavailable",{
      "The launcher could not initialize its network connection.",
      "Check the connection and try again."
    });
    return;
  }
  LauncherUpdateSnapshot initial=LauncherUpdate_GetSnapshot();
  if(initial.state==LauncherUpdateState::Idle)
    LauncherUpdate_StartCheck(installedReleaseTag());

  const SettingsPage open;
  int scroll=0;
  bool cancelRequested=false,installedSaved=false;
  beginScreenFx();
  for(;;){
    if(!beginUiFrame()){
      LauncherUpdate_Cancel();
      return;
    }
    LauncherUpdateSnapshot snapshot=LauncherUpdate_GetSnapshot();
    if(snapshot.state==LauncherUpdateState::ReadyToInstall){
      if(g_romfsReady){ romfsExit(); g_romfsReady=false; }
      LauncherUpdate_InstallDownloaded(g_launcherNroPath);
      snapshot=LauncherUpdate_GetSnapshot();
      if(snapshot.state==LauncherUpdateState::Error&&!g_romfsReady&&R_SUCCEEDED(romfsInit()))
        g_romfsReady=true;
    }
    if(snapshot.state==LauncherUpdateState::Installed&&!installedSaved){
      storeSet(g_global,INSTALLED_RELEASE_TAG_KEY,snapshot.release.tag.c_str());
      storeSave(g_global,LAUNCHER_INI);
      g_updateNoticeTag.clear();
      installedSaved=true;
    }

    const SDL_FRect panel=pagePanel();
    const float bodyX=panel.x+30,bodyY=panel.y+76,bodyWidth=panel.w-60;
    const bool downloading=snapshot.state==LauncherUpdateState::Downloading;
    const float lineHeight=ui::LineHeight(18);
    const int visibleLines=(int)((panel.y+panel.h-(downloading?84:24)-bodyY)/lineHeight);
    const auto wrappedLines=ui::Wrap(snapshot.release.notes.empty()?uiText("Release notes will appear here."):
                                     cleanReleaseNotes(snapshot.release.notes),bodyWidth-20,18);
    const int maxScroll=std::max(0,(int)wrappedLines.size()-visibleLines);
    scroll=std::max(0,std::min(scroll,maxScroll));

    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      int tx=0,ty=0; TouchKind touch=touchFeed(event,&tx,&ty);
      if(touch==TOUCH_SCROLL_UP) scroll=std::min(maxScroll,scroll+std::max(1,g_touchScrollSteps));
      else if(touch==TOUCH_SCROLL_DOWN) scroll=std::max(0,scroll-std::max(1,g_touchScrollSteps));
      else if(touch==TOUCH_TAP&&ty<ui::TOP-8&&!downloading&&snapshot.state!=LauncherUpdateState::Installed) return;
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP) scroll=std::max(0,scroll-1);
      else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) scroll=std::min(maxScroll,scroll+1);
      else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_LEFTSHOULDER) scroll=std::max(0,scroll-visibleLines);
      else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) scroll=std::min(maxScroll,scroll+visibleLines);
      else if(event.cbutton.button==BTN_CANCEL){
        if(snapshot.state==LauncherUpdateState::Downloading){ LauncherUpdate_Cancel(); cancelRequested=true; }
        else if(snapshot.state!=LauncherUpdateState::Installed) return;
      } else if(event.cbutton.button==BTN_CONFIRM){
        if(snapshot.state==LauncherUpdateState::UpdateAvailable){
          if(LauncherUpdate_StartDownload(g_launcherNroPath)) cancelRequested=false;
        } else if(snapshot.state==LauncherUpdateState::Error||snapshot.state==LauncherUpdateState::Cancelled){
          cancelRequested=false;
          LauncherUpdate_StartCheck(installedReleaseTag());
        } else if(snapshot.state==LauncherUpdateState::Installed){
          requestLauncherExitAfterUpdate();
          return;
        }
      }
    }

    snapshot=LauncherUpdate_GetSnapshot();
    std::string status;
    switch(snapshot.state){
      case LauncherUpdateState::Idle: status=uiText("Ready to check for updates"); break;
      case LauncherUpdateState::Checking: status=uiText("Checking GitHub for the latest release..."); break;
      case LauncherUpdateState::UpdateAvailable: status="Cemu "+snapshot.release.tag+" - "+uiText("Update available"); break;
      case LauncherUpdateState::UpToDate: status=uiText("You are up to date"); break;
      case LauncherUpdateState::Downloading:
        status=cancelRequested?uiText("Cancelling..."):uiText("Downloading")+" "+snapshot.release.assetName; break;
      case LauncherUpdateState::ReadyToInstall: status=uiText("Preparing installation..."); break;
      case LauncherUpdateState::Installing: status=uiText("Installing update..."); break;
      case LauncherUpdateState::Installed: status=uiText("Update installed successfully - relaunch Cemu manually"); break;
      case LauncherUpdateState::Cancelled: status=uiText("Update cancelled"); break;
      case LauncherUpdateState::Error: status=snapshot.error.empty()?uiText("Update failed"):snapshot.error; break;
    }
    drawPageFrame(uiText("Cemu Update"),{},uiText("Installed")+" "+installedReleaseTag());
    ui::Round(panel,22,ui::TILE);
    ui::Line({bodyX,panel.y+20,bodyWidth,40},status,21,
      snapshot.state==LauncherUpdateState::Error?ui::WARNING:ui::BLUE,-1,true,true);
    for(int row=0;row<visibleLines&&scroll+row<(int)wrappedLines.size();row++)
      ui::Line({bodyX,bodyY+row*lineHeight,bodyWidth-20,lineHeight},wrappedLines[scroll+row],18,ui::SOFT);
    if(maxScroll>0){
      const float track=visibleLines*lineHeight,thumb=std::max(24.f,track*visibleLines/wrappedLines.size());
      ui::Round({panel.x+panel.w-14,bodyY+(track-thumb)*scroll/maxScroll,4,thumb},2,ui::ACCENT);
    }

    if(snapshot.state==LauncherUpdateState::Downloading){
      const uint64_t total=snapshot.total?snapshot.total:snapshot.release.assetSize;
      const int percent=total?(int)std::min<uint64_t>(100,snapshot.downloaded*100/total):0;
      const float barY=panel.y+panel.h-34;
      ui::Progress({bodyX,barY,bodyWidth,12},total?(double)snapshot.downloaded/total:0.0);
      char progress[96];
      snprintf(progress,sizeof(progress),"%d%%  -  %.1f / %.1f MiB",percent,
        snapshot.downloaded/(1024.0*1024.0),total/(1024.0*1024.0));
      ui::Line({bodyX,barY-36,bodyWidth,28},progress,18,ui::SOFT,0);
      drawFooterHints({{"B","Cancel"}});
    } else {
      const char *confirm=
        snapshot.state==LauncherUpdateState::UpdateAvailable?"Download":
        snapshot.state==LauncherUpdateState::Error||snapshot.state==LauncherUpdateState::Cancelled?"Retry":
        snapshot.state==LauncherUpdateState::Installed?"Exit":nullptr;
      std::vector<FootItem> hints;
      if(confirm) hints.push_back({"A",confirm});
      if(snapshot.state!=LauncherUpdateState::Installed) hints.push_back({"B","Back"});
      drawFooterHints(hints);
    }
    drawFadeIn();
    SDL_RenderPresent(g_ren);
    waitForNextUiFrame();
  }
}

static void pollUpdateNotification() {
  const LauncherUpdateSnapshot snapshot=LauncherUpdate_GetSnapshot();
  if(snapshot.state==LauncherUpdateState::UpdateAvailable&&!snapshot.release.tag.empty()&&
     snapshot.release.tag!=g_updateNotifiedTag){
    g_updateNotifiedTag=snapshot.release.tag;
    g_updateNoticeTag=snapshot.release.tag;
    g_updateNoticeUntil=SDL_GetTicks()+9000;
  }
}

static void drawUpdateNotification() {
  if(g_updateNoticeTag.empty()||SDL_TICKS_PASSED(SDL_GetTicks(),g_updateNoticeUntil)){
    g_updateNoticeTag.clear();
    return;
  }
  const SDL_FRect box{SW-ui::Margin()-560,SH-ui::FOOTER_HEIGHT-104,560,88};
  ui::Shadow(box,22);
  ui::Round(box,22,ui::POPUP);
  ui::Symbol(ui::Icon::Download,box.x+42,box.y+box.h/2,36,ui::GREEN);
  ui::Line({box.x+78,box.y+12,box.w-100,34},"Cemu "+g_updateNoticeTag+" - "+uiText("Update available"),21,ui::INK,-1,true,true);
  ui::Line({box.x+78,box.y+44,box.w-100,28},uiText("Open Settings > Launcher > Check for Updates"),17,ui::SOFT,-1,true);
}

static const char *gridDbErrorText(int result) {
  if(result==GRIDDB_NO_KEY) return "The SteamGridDB API key was rejected.";
  if(result==GRIDDB_NO_NET) return "Could not connect to SteamGridDB.";
  if(result==GRIDDB_NOT_FOUND) return tr("No matching artwork was found.");
  return "SteamGridDB returned an unexpected error.";
}

template <typename Work>
static bool runCancellableNetworkTask(const StaticDialogText &title,const StaticDialogText &detail,Work work) {
  std::atomic_bool cancel{false},complete{false};
  std::thread worker([&]{ work(cancel); complete=true; wakeUiFromWorker(0x4e455457); });
  while(!complete.load(std::memory_order_acquire)){
    if(!beginUiFrame()){ cancel=true; break; }
    SDL_Event event;
    while(pollUiEvent(event)){
      pumpStick(event);
      int x=0,y=0;
      touchFeed(event,&x,&y);
      if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL) cancel=true;
    }
    drawStatus(title.value,cancel.load()?uiText("Cancelling..."):detail.value);
    drawCancelHint(cancel.load());
    SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
  cancel = cancel.load() || !complete.load();
  if(worker.joinable()) worker.join();
  return !cancel.load();
}

// A picture beside a page's content.
static SDL_FRect artworkPanel(){ return {ui::Margin(),ui::TOP,300,430}; }
static SDL_FRect contentPanel(){
  const SDL_FRect art=artworkPanel();
  const float x=art.x+art.w+18;
  return {x,ui::TOP,SW-ui::Margin()-x,SH-ui::TOP-ui::FOOTER_HEIGHT-22};
}

static void drawArtworkPreview(SDL_Texture *texture,const SDL_FRect &panel,const std::string &missing){
  ui::Panel(panel);
  const SDL_FRect picture{panel.x+20,panel.y+20,panel.w-40,panel.h-40};
  ui::Round(picture,12,ui::FAINT);
  if(texture){
    SDL_SetTextureAlphaMod(texture,255); SDL_SetTextureColorMod(texture,255,255,255);
    ui::Picture(texture,picture,12,false);
  } else ui::Wrapped(picture.x+10,picture.y+picture.h/2-ui::LineHeight(20),picture.w-20,missing,20,3,ui::SOFT,0);
}

static void drawGamePreview(Game &game){
  g_cover_budget=1; ensureCover(game);
  drawArtworkPreview(game.cover,artworkPanel(),tr("NO COVER"));
}

static int chooseCoverArtwork(const std::vector<GridDbArtwork> &artworks,const char *gameName,bool background=false) {
  if(artworks.empty()) return -1;
  const int count=(int)artworks.size();
  const SDL_FRect previewPanel=background?SDL_FRect{ui::Margin(),ui::TOP,680,383}:artworkPanel();
  const float listX=previewPanel.x+previewPanel.w+18;
  const SDL_FRect area{listX,ui::TOP,SW-ui::Margin()-listX,contentPanel().h};
  const std::string temporary=std::string(COVERS_DIR)+"/.sgdb-preview.img";
  const std::string name=gameName?gameName:"";
  int sel=0;
  SDL_Texture *preview=nullptr;
  bool previewFailed=false;
  ui::List list;
  const auto row=[&](int index){
    ui::Row item;
    item.label=uiText("Artwork")+" "+std::to_string(index+1);
    if(artworks[index].width>0&&artworks[index].height>0)
      item.value=std::to_string(artworks[index].width)+"x"+std::to_string(artworks[index].height);
    return item;
  };
  const PageScope page([&]{
    drawPageFrame(uiText(background?"Choose background artwork":"Choose cover artwork"),name);
    drawArtworkPreview(preview,previewPanel,previewFailed?tr("Preview unavailable"):"");
    list.Layout(area,count);
    list.Draw(sel,row);
  });
  auto releasePreview=[&](){ if(preview) SDL_DestroyTexture(preview); preview=nullptr; remove(temporary.c_str()); };
  auto loadPreview=[&](int index){
    releasePreview(); previewFailed=false;
    const std::string &url=artworks[index].thumbnailUrl.empty()?artworks[index].url:artworks[index].thumbnailUrl;
    int result=GRIDDB_CANCELLED;
    runCancellableNetworkTask("Loading artwork preview",name,
      [&](const std::atomic_bool &cancel){ result=griddb_download_image(url,temporary,&cancel); });
    if(result==GRIDDB_OK) preview=loadScaledTexture(temporary,(int)previewPanel.w-40,(int)previewPanel.h-40,true);
    previewFailed=preview==nullptr; remove(temporary.c_str());
  };
  mkdir(COVERS_DIR,0777);
  loadPreview(0);
  beginScreenFx();
  for(;;){
    if(!beginUiFrame()){ releasePreview(); return -1; }
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const int previous=sel;
      const RowInput input=rowInput(event,list,count,sel,row);
      if(input.kind==RowInput::Back){ releasePreview(); return -1; }
      // A touch only shows the artwork; the button or a second touch takes it.
      if(input.kind==RowInput::Choose&&sel==previous){ releasePreview(); return sel; }
      if(sel!=previous) loadPreview(sel);
    }
    g_page();
    drawFooterHints({{"A","Use artwork"},{"B",background?"Skip background":"Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static void downloadCover(Game &g,const SDL_FRect &row) {
  std::string key=steamGridDbKey();
  if (key.empty()) {
    if(promptAndSaveSteamGridDbKey(tr("Enter your free SteamGridDB API key"),false)) key=steamGridDbKey();
    else { toastStatic("A SteamGridDB API key is required"); return; }
  }
  mkdir(COVERS_DIR, 0777);
  std::string query=g.title;
  GridDbGameResult selectedGame;
  for(;;){
    std::vector<GridDbGameResult> matches;
    int searchResult=GRIDDB_CANCELLED;
    if(!runCancellableNetworkTask("Download cover","Searching SteamGridDB...",
       [&](const std::atomic_bool &cancel){ searchResult=griddb_search_games(key,query,matches,&cancel); })) return;
    if(searchResult==GRIDDB_NO_KEY){
      if(!promptAndSaveSteamGridDbKey(tr("SteamGridDB API key rejected"),false)) return;
      key=steamGridDbKey();
      continue;
    }
    if(searchResult!=GRIDDB_OK&&searchResult!=GRIDDB_NOT_FOUND){
      modalMessageStatic("Cover search failed",{uiText(gridDbErrorText(searchResult))});
      return;
    }
    std::vector<std::string> labels={uiText("Custom search...")};
    for(const auto &match:matches) labels.push_back(match.name);
    std::vector<const char*> names;
    names.reserve(labels.size());
    for(const auto &label:labels) names.push_back(label.c_str());
    int gameIndex=dropdown(row,names.data(),(int)names.size(),-1);
    if(gameIndex<0) return;
    if(gameIndex==0){
      char custom[256];
      if(!promptTextStatic("Custom SteamGridDB search",query.c_str(),custom,sizeof(custom))) continue;
      std::string nextQuery=trim(custom);
      if(!nextQuery.empty()) query=std::move(nextQuery);
      continue;
    }
    selectedGame=matches[gameIndex-1];
    break;
  }

  std::vector<GridDbArtwork> artworks;
  int result=GRIDDB_CANCELLED;
  if(!runCancellableNetworkTask("Download cover","Loading available artwork...",
     [&](const std::atomic_bool &cancel){ result=griddb_fetch_artworks(key,selectedGame.id,artworks,&cancel); })) return;
  if(result!=GRIDDB_OK){ modalMessageStatic("Artwork search failed",{uiText(gridDbErrorText(result))}); return; }
  int artworkIndex=chooseCoverArtwork(artworks,selectedGame.name.c_str());
  if(artworkIndex<0) return;

  const bool continueArtwork=runCancellableNetworkTask("Download cover","Downloading selected cover...",
     [&](const std::atomic_bool &cancel){ result=griddb_download_image(artworks[artworkIndex].url,coverPath(g),&cancel); });
  if(result!=GRIDDB_OK){ if(continueArtwork) toastStatic("Cover download failed"); return; }
  reloadCover(g);
  storeSet(g_global,artworkKey(g,"GameId").c_str(),std::to_string(selectedGame.id).c_str());
  storeSet(g_global,artworkKey(g,"BackgroundMissing").c_str(),"false");
  storeSave(g_global,LAUNCHER_INI);
  if(!continueArtwork) return;
  std::vector<GridDbArtwork> backgrounds;
  if(!runCancellableNetworkTask("Loading background artwork",selectedGame.name,
     [&](const std::atomic_bool &cancel){ result=griddb_fetch_backgrounds(key,selectedGame.id,backgrounds,&cancel); })) return;
  if(result==GRIDDB_NOT_FOUND){
    storeSet(g_global,artworkKey(g,"BackgroundMissing").c_str(),"true");
    storeSave(g_global,LAUNCHER_INI);
    toastStatic("Cover downloaded. No background artwork was found."); return;
  }
  if(result!=GRIDDB_OK){
    modalMessageStatic("Background search failed",{"Cover downloaded",uiText(gridDbErrorText(result))}); return;
  }
  const int backgroundIndex=chooseCoverArtwork(backgrounds,selectedGame.name.c_str(),true);
  if(backgroundIndex<0){ toastStatic("Cover downloaded"); return; }
  runCancellableNetworkTask("Downloading selected background",selectedGame.name,
     [&](const std::atomic_bool &cancel){ result=griddb_download_image(backgrounds[backgroundIndex].url,backgroundPath(g),&cancel); });
  if(result==GRIDDB_OK){ reloadBackground(g); toastStatic("Cover and background downloaded"); }
  else if(result!=GRIDDB_CANCELLED)
    modalMessageStatic("Background download failed",{"Cover downloaded",uiText(gridDbErrorText(result))});
}

static void importCoverFromFile(Game &g){
  const std::string selected=browseCoverImage(parentFolder(g.path));if(selected.empty())return;
  mkdir(COVERS_DIR,0777);const std::string destination=coverPath(g),temporary=destination+".tmp";
  bool imported=false;std::string reason,detail;
  if(!runCancellableNetworkTask("Importing local cover",fileNameOf(selected),[&](const std::atomic_bool &cancel){
    const auto fail=[&](const char *message,const char *technical=nullptr){reason=message;if(technical)detail=technical;remove(temporary.c_str());};
    struct stat info{};if(cancel.load())return;
    if(stat(selected.c_str(),&info)!=0||!S_ISREG(info.st_mode)){fail("The selected cover file is unavailable.",strerror(errno));return;}
    if(info.st_size<1||(uint64_t)info.st_size>32ull*1024*1024){fail("The selected cover file is too large.");return;}
    if(!recoverAtomicFile(destination)){fail("Cemu could not prepare the cover file safely.",strerror(errno));return;}
    using Surface=std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)>;Surface source{IMG_Load(selected.c_str()),SDL_FreeSurface};
    if(!source){fail("The selected file is not a supported image.",IMG_GetError());return;}
    if(source->w<=0||source->h<=0||source->w>8192||source->h>8192||(uint64_t)source->w*(uint64_t)source->h>16ull*1024*1024){fail("The selected image dimensions are too large.");return;}
    if(cancel.load())return;
    Surface converted{SDL_ConvertSurfaceFormat(source.get(),SDL_PIXELFORMAT_RGBA32,0),SDL_FreeSurface};source.reset();
    if(!converted||IMG_SavePNG(converted.get(),temporary.c_str())!=0){fail("Cemu could not convert the selected image to PNG.",IMG_GetError());return;}
    converted.reset();if(cancel.load()){remove(temporary.c_str());return;}Surface verify{IMG_Load(temporary.c_str()),SDL_FreeSurface};
    if(!verify||verify->w<=0||verify->h<=0){fail("Cemu could not verify the converted cover.",IMG_GetError());return;}verify.reset();
    FILE *saved=fopen(temporary.c_str(),"rb+");if(!saved){fail("Cemu could not save the converted cover.",strerror(errno));return;}
    const bool synced=fsync(fileno(saved))==0,closed=fclose(saved)==0;if(!synced||!closed){fail("Cemu could not save the converted cover.",strerror(errno));return;}
    if(cancel.load()){remove(temporary.c_str());return;}if(!replaceAtomic(destination,temporary)){fail("Cemu could not replace the current cover safely.",strerror(errno));return;}imported=true;
  }))return;
  if(imported){reloadCover(g);toastStatic("Cover imported");return;}
  std::vector<std::string> lines{std::string(LauncherLocalization::Translate(reason.empty()?"The selected cover could not be imported safely.":reason))};if(!detail.empty())lines.push_back(detail);
  modalMessage(LauncherLocalization::Translate("Cover import failed").data(),lines);
}

static void coverSettings(Game &g){
  int selection=0;
  const SDL_FRect content=contentPanel();
  const SDL_FRect cards[2]={{content.x,content.y,content.w,206},{content.x,content.y+224,content.w,206}};
  static const char *titles[2]={"Download from SteamGridDB","Import cover from file"};
  static const char *kinds[2]={"Online artwork","Local image"};
  static const char *descriptions[2]={"Choose a game cover, then select optional background artwork for the Classic theme.","Choose a PNG, JPEG, WebP or BMP image from SD, USB or SMB storage. It is validated and saved safely as PNG."};
  const auto removeCustom=[&]{const std::string path=coverPath(g);if(!regularFileExists(path)||!confirmBoxStatic("Remove custom cover?",{"The downloaded or imported cover will be deleted.","The launcher will use the game's embedded artwork when available."},"Remove"))return;
    if(remove(path.c_str())!=0&&errno!=ENOENT)modalMessageStatic("Cover removal failed",{std::string(strerror(errno))});else{fsdevCommitDevice("sdmc");reloadCover(g);toastStatic("Custom cover removed");}};
  bool hasCustom=regularFileExists(coverPath(g));
  const PageScope page([&]{
    drawPageFrame(uiText("Cover settings"),g.title);
    drawGamePreview(g);
    for(int index=0;index<2;index++){
      const SDL_FRect &card=cards[index];const bool current=index==selection;
      ui::Panel(card,current);
      ui::Symbol(index?ui::Icon::Folder:ui::Icon::Download,card.x+42,card.y+42,44,index?ui::ORANGE:ui::BLUE);
      const float x=card.x+84,width=card.w-84-24;
      ui::Line({x,card.y+20,width,24},tr(kinds[index]),17,ui::SOFT);
      ui::Line({x,card.y+44,width,36},tr(titles[index]),23,ui::INK,-1,current,true);
      ui::Wrapped(x,card.y+92,width,tr(descriptions[index]),18,4,ui::SOFT);
    }
  });
  beginScreenFx();
  for(;;){
    if(!beginUiFrame())return;
    SDL_Event event;navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);int tx=0,ty=0;TouchKind touch=touchFeed(event,&tx,&ty);bool choose=false;
      if(touch==TOUCH_TAP){
        if(ty<ui::TOP-8)return;
        for(int index=0;index<2;index++)if(ui::Contains(cards[index],(float)tx,(float)ty)){selection=index;choose=true;}
      }
      if(event.type==SDL_CONTROLLERBUTTONDOWN){
        if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_LEFT||event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP)selection=0;
        else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT||event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN)selection=1;
        else if(event.cbutton.button==BTN_CONFIRM)choose=true;
        else if(event.cbutton.button==BTN_Y&&hasCustom){removeCustom();hasCustom=regularFileExists(coverPath(g));}
        else if(event.cbutton.button==BTN_CANCEL)return;
      }
      if(choose){if(selection==0)downloadCover(g,cards[0]);else importCoverFromFile(g);hasCustom=regularFileExists(coverPath(g));}
    }
    g_page();
    if(hasCustom)drawFooterHints({{"A","Choose"},{"Y","Remove"},{"B","Back"}});
    else drawFooterHints({{"A","Choose"},{"B","Back"}});
    drawFadeIn();
    SDL_RenderPresent(g_ren);waitForNextUiFrame();
  }
}

static void downloadAllCovers() {
  std::string key=steamGridDbKey();
  if(key.empty()){
    if(promptAndSaveSteamGridDbKey(tr("Enter your free SteamGridDB API key"),false)) key=steamGridDbKey();
    else { toastStatic("A SteamGridDB API key is required"); return; }
  }
  mkdir(COVERS_DIR,0777);
  struct CoverJob { std::string gameKey,title,cover,background; long id=0; };
  struct ArtworkResult { std::string gameKey; long id=0; bool cover=false,background=false,backgroundMissing=false; };
  std::vector<CoverJob> pending;
  for(const Game &game:g_games){
    const bool cover=!regularFileExists(existingCoverPath(game));
    const bool background=!regularFileExists(backgroundPath(game))&&
        strcmp(storeGet(g_global,artworkKey(game,"BackgroundMissing").c_str(),"false"),"true");
    if(cover||background)
      pending.push_back({game.key,game.title,cover?coverPath(game):std::string{},background?backgroundPath(game):std::string{},
                        strtol(storeGet(g_global,artworkKey(game,"GameId").c_str(),"0"),nullptr,10)});
  }
  if(pending.empty()){ toastStatic("All artwork already downloaded"); return; }
  std::atomic_int ok{0},fail{0};
  std::vector<ArtworkResult> downloaded;
  const std::string detail=std::to_string(pending.size())+" "+uiText("games queued");
  std::atomic_int lastResult{GRIDDB_OK};
  const bool finished=runCancellableNetworkTask("Downloading artwork",detail,[&](const std::atomic_bool &taskCancel){
    for(const auto &job:pending){
      if(taskCancel.load(std::memory_order_acquire)) break;
      ArtworkResult saved;saved.gameKey=job.gameKey;saved.id=job.id;
      int result=GRIDDB_OK;
      if(saved.id<=0){
        std::vector<GridDbGameResult> matches;
        result=griddb_search_games(key,job.title,matches,&taskCancel);
        if(result==GRIDDB_OK) saved.id=matches.front().id;
      }
      if(result!=GRIDDB_OK){
        lastResult=result;
        if(result!=GRIDDB_CANCELLED) fail.fetch_add(1,std::memory_order_relaxed);
        if(result==GRIDDB_NO_KEY) break;
        continue;
      }
      bool failed=false;
      if(!job.cover.empty()){
        std::vector<GridDbArtwork> artworks;
        result=griddb_fetch_artworks(key,saved.id,artworks,&taskCancel);
        if(result==GRIDDB_OK) result=griddb_download_image(artworks.front().url,job.cover,&taskCancel);
        saved.cover=result==GRIDDB_OK;
        failed=result!=GRIDDB_OK&&result!=GRIDDB_CANCELLED;
      }
      if(!job.background.empty()&&!taskCancel.load(std::memory_order_acquire)){
        result=griddb_fetch_background(key,saved.id,job.background,&taskCancel);
        saved.background=result==GRIDDB_OK;saved.backgroundMissing=result==GRIDDB_NOT_FOUND;
        failed|=result!=GRIDDB_OK&&result!=GRIDDB_NOT_FOUND&&result!=GRIDDB_CANCELLED;
      }
      if(saved.cover||saved.background) ok.fetch_add(1,std::memory_order_relaxed);
      if(failed) fail.fetch_add(1,std::memory_order_relaxed);
      downloaded.emplace_back(std::move(saved));
      lastResult=result;
      if(result==GRIDDB_NO_KEY) break;
    }
  });
  for(const auto &saved:downloaded) if(Game *game=findGameByKey(saved.gameKey)){
    storeSet(g_global,artworkKey(*game,"GameId").c_str(),std::to_string(saved.id).c_str());
    if(saved.background||saved.backgroundMissing)
      storeSet(g_global,artworkKey(*game,"BackgroundMissing").c_str(),saved.backgroundMissing?"true":"false");
    if(saved.cover) reloadCover(*game);
    if(saved.background) reloadBackground(*game);
  }
  storeSave(g_global,LAUNCHER_INI);
  if(lastResult.load()==GRIDDB_NO_KEY)
    modalMessageStatic("SteamGridDB API key rejected",{"Update the saved API key in Launcher settings."});
  char message[128]; snprintf(message,sizeof(message),tr("Artwork: %d updated, %d failed%s"),ok.load(),fail.load(),finished?"":tr(" (cancelled)"));
  toast(message);
}

static bool writeEnabledPacks(const std::vector<CemuGraphicPack> &enabled) {
  std::string text;
  auto valid = [](const std::string &value) { return value.find_first_of("\t\r\n") == std::string::npos; };
  for (auto &pk : enabled) {
    if (pk.rulesRel.empty() || !valid(pk.rulesRel)) return false;
    text += pk.rulesRel;
    for (auto &pr : pk.presets) {
      if (!valid(pr.category) || pr.category.find('=') != std::string::npos || !valid(pr.preset)) return false;
      text += '\t';
      text += pr.category;
      text += '=';
      text += pr.preset;
    }
    text += '\n';
  }
  return writeAtomicText(ENABLED_PACKS_FILE, text);
}

struct PackSel { bool enabled = false; std::vector<std::pair<std::string, std::string>> choices; };

static std::vector<std::string> gfxSplitPath(const std::string &s) {
  std::vector<std::string> t; size_t a = 0;
  while (a <= s.size()) { size_t sl = s.find('/', a); std::string x = s.substr(a, sl == std::string::npos ? s.size() - a : sl - a);
    if (!x.empty()) t.push_back(x);
    if (sl == std::string::npos) break;
    a = sl + 1;
  }
  return t;
}
static std::string gfxGameOf(const GfxPack &p) { auto t = gfxSplitPath(p.path); return t.empty() ? p.name : t[0]; }
static void gfxCatLeaf(const GfxPack &p, std::string &cat, std::string &leaf) {
  auto t = gfxSplitPath(p.path);
  if (t.size() >= 3) { cat = t[1]; leaf.clear(); for (size_t i = 2; i < t.size(); i++) { if (!leaf.empty()) leaf += " / "; leaf += t[i]; } }
  else if (t.size() == 2) { cat = "General"; leaf = t[1]; }
  else { cat = "General"; leaf = t.empty() ? p.name : t[0]; }
  if (leaf.empty()) leaf = p.name;
}

struct GfxRow { std::string label; int packIndex; };
// The packs of a game, in a group for each category.
struct GfxRows { std::vector<GfxRow> rows; std::vector<ui::List::Group> groups; };
static GfxRows gfxBuildGameRows(const std::vector<GfxPack> &packs, const std::string &gameName, bool perGame) {
  struct It { std::string cat, leaf; int idx; };
  std::vector<It> items;
  for (int i = 0; i < (int)packs.size(); i++) {
    if (!perGame && gfxGameOf(packs[i]) != gameName) continue;
    std::string cat, leaf; gfxCatLeaf(packs[i], cat, leaf);
    items.push_back({cat, leaf, i});
  }
  std::sort(items.begin(), items.end(), [](const It &a, const It &b) { return a.cat != b.cat ? a.cat < b.cat : a.leaf < b.leaf; });
  GfxRows result;
  for (size_t i = 0; i < items.size(); i++) {
    if (!i || items[i].cat != items[i - 1].cat) result.groups.push_back({(int)i, uiText(items[i].cat.c_str())});
    result.rows.push_back({items[i].leaf, items[i].idx});
  }
  return result;
}
struct GfxCat { std::string category; std::vector<int> presetIdx; };
static std::vector<GfxCat> gfxGroupPresets(const GfxPack &p) {
  std::vector<GfxCat> cats;
  for (int i = 0; i < (int)p.presets.size(); i++) { const std::string &c = p.presets[i].category; int ci = -1;
    for (int k = 0; k < (int)cats.size(); k++) if (cats[k].category == c) { ci = k; break; }
    if (ci < 0) { cats.push_back({c, {}}); ci = (int)cats.size() - 1; } cats[ci].presetIdx.push_back(i); }
  return cats;
}
static std::string gfxCatDefault(const GfxPack &p, const GfxCat &c) {
  for (int i : c.presetIdx) if (p.presets[i].isDefault) return p.presets[i].name;
  return c.presetIdx.empty() ? "" : p.presets[c.presetIdx[0]].name;
}

static int downloadLatestGraphicPacks() {
  showStatus(uiText("Graphics Packs"),uiText("Downloading latest graphic packs..."));
  appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
  const int result=gfxpacks_downloadLatest(GRAPHICPACKS_DIR);
  appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
  toast(tr(result==GFX_OK?"Packs updated":result==GFX_UPTODATE?"Already up to date":
           result==GFX_NET_FAIL?"Download failed (network)":"Extract failed"));
  return result;
}

static int chooseShaderPackType(const std::string &name,const std::array<bool,2> &installed) {
  static int selected=0;
  static const char *labels[]={DEKO_NAME " Shaders","CEMU Transferable shaders"};
  static const char *descriptions[]={"Precompiled for " DEKO3D_NAME ", reducing first-time compilation.",
                                     "For all renderers; needs compilation on your Switch."};
  constexpr float inset=26,itemHeight=110,height=352;
  const float width=ui::PopupWidth(760);
  const SDL_FRect box=ui::PopupRect(width,height);
  const auto itemRect=[&](int index){ return SDL_FRect{box.x+inset,box.y+96+index*(itemHeight+10),width-inset*2,itemHeight}; };
  for(;;){
    if(!beginUiFrame()) return -1;
    SDL_Event event;navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      int tx=0,ty=0;
      if(touchFeed(event,&tx,&ty)==TOUCH_TAP){
        for(int index=0;index<2;index++) if(ui::Contains(itemRect(index),(float)tx,(float)ty)) return selected=index;
        if(!ui::Contains(box,(float)tx,(float)ty)) return -1;
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      const int button=event.cbutton.button;
      if(button==BTN_CANCEL) return -1;
      if(button==BTN_CONFIRM) return selected;
      if(button==SDL_CONTROLLER_BUTTON_DPAD_UP||button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) selected=1-selected;
    }
    g_page();
    ui::Popup(width,height);
    ui::Line({box.x+inset,box.y+18,width-inset*2,38},tr("Shader packs"),25,ui::INK,-1,false,true);
    ui::Line({box.x+inset,box.y+56,width-inset*2,26},name,17,ui::BLUE,-1,true);
    for(int index=0;index<2;index++){
      const SDL_FRect rect=itemRect(index);
      const bool current=index==selected;
      ui::Round(rect,14,current?ui::INK:ui::BUTTON);
      const float x=rect.x+20,textWidth=rect.w-40;
      ui::Line({x,rect.y+10,textWidth,32},tr(labels[index]),21,current?ui::ON_INK:ui::INK,-1,false,true);
      if(installed[index]) ui::Line({x,rect.y+10,textWidth,32},tr("Installed"),17,current?ui::ON_INK:ui::GOOD,1);
      ui::Wrapped(x,rect.y+46,textWidth,tr(descriptions[index]),18,2,current?ui::ON_INK:ui::SOFT);
    }
    drawFooterHints({{"A","Download"},{"B","Back"}});
    SDL_RenderPresent(g_ren);waitForNextUiFrame();
  }
}

static void shaderPacksScreen() {
  if(!griddb_global_init()){
    modalMessageStatic("Shader packs",{"Could not initialize the network."});
    return;
  }
  const SettingsPage open;
  const std::string cacheDir=std::string(DATA_DIR)+"/cache";
  std::vector<ShaderPacks::Pack> packs;
  std::vector<std::array<bool,2>> installed;
  int sel=0;
  const auto packName=[&](int index){ return index?packs[index-1].name+" ("+packs[index-1].region+")":uiText("Full shader pack"); };
  // Which types of a row's shaders are there. The first row is all packs.
  const auto rowInstalled=[&](int index){
    std::array<bool,2> status{};
    for(int type=0;type<2;type++)
      status[type]=index?index<=(int)installed.size()&&installed[index-1][type]:
        !installed.empty()&&std::all_of(installed.begin(),installed.end(),[type](const auto &entry){return entry[type];});
    return status;
  };
  const auto row=[&](int index){
    const auto status=rowInstalled(index);
    ui::Row item;
    item.label=index?packName(index):uiText("Download full shader pack");
    item.kind=ui::Row::Opens;
    if(!index) item.icon=ui::Icon::Download;
    if(status[0]||status[1]){ item.value=tr("Installed"); item.valueColor=ui::GOOD; }
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    list.Layout(drawPageFrame(uiText("Shader packs")),1+(int)packs.size(),{{0,""},{1,""}},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  auto refreshInstalled=[&](){
    installed.clear();
    for(const auto &pack:packs){
      std::array<bool,2> status{};
      for(int type=0;type<2;type++) status[type]=ShaderPacks::IsInstalled(cacheDir,pack,static_cast<ShaderPacks::Type>(type));
      installed.push_back(status);
    }
  };
  auto loadCatalog=[&](){
    std::string error;
    bool loaded=false;
    const bool finished=runCancellableNetworkTask("Shader packs","Loading available shader packs...",
      [&](const std::atomic_bool &cancel){
        try { loaded=ShaderPacks::LoadCatalog(packs,error,cancel); if(loaded) refreshInstalled(); }
        catch(const std::exception &){ error="Could not load the shader-pack catalog."; }
      });
    if(finished&&!loaded) modalMessageStatic("Shader packs",{error});
  };
  auto download=[&](const ShaderPacks::Pack *pack,ShaderPacks::Type type){
    ShaderPacks::Progress progress;
    std::atomic_bool cancel{false},complete{false};
    bool success=false;
    std::string error;
    std::thread worker([&]{
      try { success=ShaderPacks::Install(cacheDir,pack,progress,cancel,error,type); refreshInstalled(); }
      catch(const std::exception &){ error="Could not install the shader pack."; }
      complete.store(true,std::memory_order_release);
      wakeUiFromWorker(0x53484452);
    });
    while(!complete.load(std::memory_order_acquire)){
      if(!beginUiFrame()){ cancel=true; break; }
      SDL_Event event;
      while(pollUiEvent(event)){
        pumpStick(event);
        int tx=0,ty=0;
        touchFeed(event,&tx,&ty);
        if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL) cancel=true;
      }
      const auto phase=progress.phase.load();
      const char *status=phase==ShaderPacks::Phase::Extracting?"Extracting shader caches...":
                         phase==ShaderPacks::Phase::Installing?"Installing shader caches...":"Downloading shader caches...";
      const uint64_t current=progress.current.load(),total=progress.total.load();
      char detail[96];
      const int percent=total?(int)(std::min(current,total)*100/total):0;
      if(phase==ShaderPacks::Phase::Downloading)
        snprintf(detail,sizeof(detail),"%d%%  -  %.1f / %.1f MiB",percent,current/(1024.0*1024.0),total/(1024.0*1024.0));
      else snprintf(detail,sizeof(detail),"%d%%  -  %llu / %llu",percent,(unsigned long long)current,(unsigned long long)total);
      drawStatus(pack?pack->name:uiText("Full shader pack"),uiText(cancel.load()?"Cancelling...":status),
                 total?double(current)/double(total):0.0,detail);
      drawCancelHint(cancel.load());
      SDL_RenderPresent(g_ren); waitForNextUiFrame();
    }
    if(!complete.load(std::memory_order_acquire)) cancel=true;
    worker.join();
    if(success) toastStatic("Shader pack installed");
    else if(!cancel.load()) modalMessageStatic("Shader download failed",{error});
  };
  loadCatalog();
  beginScreenFx();
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,1+(int)packs.size(),sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind==RowInput::Choose){
        const int type=chooseShaderPackType(packName(sel),rowInstalled(sel));
        if(type>=0) download(sel?&packs[sel-1]:nullptr,static_cast<ShaderPacks::Type>(type));
        if(packs.empty()) loadCatalog();
        break;
      } else if(input.kind==RowInput::Button&&input.value==BTN_Y){
        loadCatalog(); sel=0; break;
      } else if(input.kind==RowInput::Button&&input.value==BTN_X)
        showHelpCard("Shader packs",packName(sel),"Shader cache download",
                     "Choose precompiled " DEKO_NAME " shaders or Cemu transferable shaders.",
                     sel?packs[sel-1].titleId:std::string{},"Shader pack");
    }
    sel=std::clamp(sel,0,(int)packs.size());
    g_page();
    drawPageHints({{"A","Download"},{"X","Info"},{"Y","Refresh"},{"B","Back"}});
    drawFadeIn();SDL_RenderPresent(g_ren);waitForNextUiFrame();
  }
}

// The description of the selected pack is in a panel below the rows.
static constexpr float PACK_TEXT_HEIGHT = 112;
static SDL_FRect packRowsArea(SDL_FRect panel) { panel.h -= PACK_TEXT_HEIGHT + 18; return panel; }
static void drawPackDescription(const SDL_FRect &panel, const std::string &text) {
  if (text.empty()) return;
  const SDL_FRect box{panel.x, panel.y + panel.h - PACK_TEXT_HEIGHT, panel.w, PACK_TEXT_HEIGHT};
  ui::Round(box, 22, ui::TILE);
  ui::Wrapped(box.x + 28, box.y + 17, box.w - 56, text, 18, 3, ui::SOFT);
}

static void openPackPanel(const GfxPack &p, PackSel &s) {
  auto cats = gfxGroupPresets(p);
  auto choiceRef = [&](const std::string &cat) -> std::string & {
    for (auto &ch : s.choices) if (ch.first == cat) return ch.second;
    s.choices.push_back({cat, ""}); return s.choices.back().second;
  };
  for (auto &c : cats) { auto &ref = choiceRef(c.category); if (ref.empty()) ref = gfxCatDefault(p, c); }
  int sel = 0;
  const int count = 1 + (int)cats.size();
  const auto label = [&](int index) { return index == 0 ? uiText("Enabled") : cats[index - 1].category.empty() ? uiText("Options") : cats[index - 1].category; };
  const auto presetIndex = [&](const GfxCat &c) {
    for (int k = 0; k < (int)c.presetIdx.size(); k++) if (p.presets[c.presetIdx[k]].name == choiceRef(c.category)) return k;
    return 0;
  };
  const SettingsPage open;
  ui::List list;
  const auto row = [&](int index) {
    ui::Row item;
    item.label = label(index);
    if (index == 0) { item.kind = ui::Row::Toggle; item.on = s.enabled; return item; }
    item.kind = ui::Row::Stepped;
    item.enabled = s.enabled;
    item.value = choiceRef(cats[index - 1].category);
    return item;
  };
  const PageScope page([&] {
    const SDL_FRect panel = drawPageFrame(p.name, p.path);
    list.Layout(p.description.empty() ? panel : packRowsArea(panel), count, {{0, ""}, {1, ""}}, g_rail != nullptr);
    drawRows(list, sel, row);
    drawPackDescription(panel, p.description);
  });
  for (;;) {
    if (!beginUiFrame() || railLeaving()) return;
    SDL_Event e;
    navRepeat();
    while (pollUiEvent(e)) {
      const RowInput input = rowInput(e, list, count, sel, row);
      if (input.kind == RowInput::Back) return;
      if (input.kind == RowInput::Choose && sel == 0) s.enabled = !s.enabled;
      else if (input.kind == RowInput::Choose || input.kind == RowInput::Step) {
        const GfxCat &c = cats[sel - 1];
        const int presets = (int)c.presetIdx.size(), current = presetIndex(c);
        int pick = (current + input.value + presets) % presets;
        if (input.kind == RowInput::Choose) {
          std::vector<const char *> labels;
          for (int preset : c.presetIdx) labels.push_back(p.presets[preset].name.c_str());
          pick = dropdown(list.RowRect(sel), labels.data(), presets, current);
        }
        if (pick >= 0) choiceRef(c.category) = p.presets[c.presetIdx[pick]].name;
      } else if (input.kind == RowInput::Button && input.value == BTN_X) {
        if (sel == 0)
          showHelpCard(p.name, "Enabled", "Graphics pack",
                       p.description.empty() ? uiText("Enables or disables this graphics pack and all of its selected presets for the current game.") : p.description,
                       uiText(s.enabled ? "On" : "Off"), "Graphics pack option");
        else
          showHelpCard(p.name, label(sel), "Graphics pack preset",
                       "Selects the preset used by this graphics pack. The pack must be enabled for this choice to take effect.",
                       choiceRef(cats[sel - 1].category), "Graphics pack option");
      }
    }
    g_page();
    if (sel == 0 || s.enabled) drawPageHints({{"A", sel ? "Select" : "Change"}, {"X", "Info"}, {"B", "Back"}});
    else drawPageHints({{"X", "Info"}, {"B", "Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static void gfxPackScreen(uint64_t filterTitleId) {
  bool perGame = (filterTitleId != 0);
  auto load = [&](std::vector<GfxPack> &packs) {
    packs = gfxpacks_enumerate(GRAPHICPACKS_DIR);
    if (perGame) { std::vector<GfxPack> f;
      for (auto &p : packs) { bool m = p.universal; for (auto id : p.titleIds) if (id == filterTitleId) m = true; if (m) f.push_back(p); }
      packs.swap(f); }
  };
  std::vector<GfxPack> packs; load(packs);
  std::vector<CemuGraphicPack> enabledBefore;
  const bool enabledLoaded = readEnabledPacks(enabledBefore);
  std::map<std::string, PackSel> selByRel;
  for (auto &pk : enabledBefore) { PackSel s; s.enabled = true; for (auto &pr : pk.presets) s.choices.push_back({pr.category, pr.preset}); selByRel[pk.rulesRel] = s; }
  auto commit = [&]() -> bool {
    if (!enabledLoaded) return false;
    std::vector<CemuGraphicPack> out = perGame ? enabledBefore : std::vector<CemuGraphicPack>{};
    for (auto &p : packs) { auto it = selByRel.find(p.rulesRel);
      if (perGame) out.erase(std::remove_if(out.begin(), out.end(), [&](const CemuGraphicPack &pk) { return pk.rulesRel == p.rulesRel; }), out.end());
      if (it != selByRel.end() && it->second.enabled) { CemuGraphicPack g; g.rulesRel = p.rulesRel;
        for (auto &ch : it->second.choices) g.presets.push_back({ch.first, ch.second});
        out.push_back(std::move(g));
      }
    }
    return writeEnabledPacks(out);
  };
  auto buildGames = [&](std::vector<std::string> &games) { games.clear();
    for (auto &p : packs) { std::string g = gfxGameOf(p); bool f = false; for (auto &x : games) if (x == g) { f = true; break; } if (!f) games.push_back(g); }
    std::sort(games.begin(), games.end()); };
  auto packValue = [&](const GfxPack &p, const PackSel &s) -> std::string {
    if (!s.enabled) return uiText("Off");
    auto cats = gfxGroupPresets(p);
    if (cats.empty() || cats.size() > 2) return uiText("On");
    std::string v;
    for (auto &c : cats) {
      std::string cur;
      for (auto &ch : s.choices) if (ch.first == c.category) { cur = ch.second; break; }
      if (cur.empty()) cur = gfxCatDefault(p, c);
      if (!v.empty()) v += ", ";
      v += cur;
    }
    return v.empty() ? uiText("On") : v;
  };

  // The games with packs, or the packs of one of them.
  bool inGame = perGame;
  std::vector<std::string> games; buildGames(games);
  GfxRows found; if (perGame) found = gfxBuildGameRows(packs, "", true);
  int sel = 0, gameSel = 0;
  const auto rowCount = [&] { return inGame ? std::max(1, (int)found.rows.size()) : 1 + (int)games.size(); };
  const auto isDownload = [&](int index) { return inGame ? found.rows.empty() : index == 0; };
  const auto packAt = [&](int index) -> const GfxPack & { return packs[found.rows[index].packIndex]; };
  const auto row = [&](int index) {
    ui::Row item;
    if (isDownload(index)) { item.label = uiText("Download latest packs"); item.icon = ui::Icon::Download; return item; }
    item.kind = ui::Row::Opens;
    if (!inGame) { item.label = games[index - 1]; return item; }
    const GfxPack &p = packAt(index);
    const PackSel &s = selByRel[p.rulesRel];
    item.label = found.rows[index].label;
    if (p.presets.empty()) { item.kind = ui::Row::Toggle; item.on = s.enabled; return item; }
    item.value = packValue(p, s);
    if (s.enabled) item.valueColor = ui::GOOD;
    return item;
  };
  const SettingsPage open;
  ui::List list;
  const PageScope page([&] {
    const SDL_FRect panel = drawPageFrame(uiText("Graphics Packs"), inGame && !perGame ? games[gameSel - 1] : std::string{});
    const bool listed = inGame && !found.rows.empty(), empty = !listed && (inGame || games.empty());
    if (listed) list.Layout(packRowsArea(panel), rowCount(), found.groups, g_rail != nullptr);
    else list.Layout(panel, rowCount(), {{0, ""}, {1, ""}}, g_rail != nullptr && !empty);
    drawRows(list, sel, row);
    if (listed) drawPackDescription(panel, packAt(sel).description);
    const SDL_FRect &rows = list.PanelRect();
    if (empty) ui::Wrapped(panel.x + 30, rows.y + rows.h + 24, panel.w - 60,
                           tr(inGame ? "No packs available for this game" : "No graphics packs installed"), 20, 2, ui::SOFT, 0);
  });
  const auto leave = [&] { if (!commit()) toastStatic("Could not save graphics packs"); };

  beginScreenFx();
  for (;;) {
    if (!beginUiFrame()) return;
    if (railLeaving()) { leave(); return; }
    SDL_Event e;
    navRepeat();
    while (pollUiEvent(e)) {
      const RowInput input = rowInput(e, list, rowCount(), sel, row);
      if (railLeaving()) break;
      if (input.kind == RowInput::Back) {
        if (!inGame || perGame) { leave(); return; }
        inGame = false; sel = gameSel; list.Reset();
      } else if (input.kind == RowInput::Choose && isDownload(sel)) {
        downloadLatestGraphicPacks();
        load(packs); buildGames(games);
        if (perGame) found = gfxBuildGameRows(packs, "", true);
        sel = 0;
      } else if (input.kind == RowInput::Choose && !inGame) {
        gameSel = sel;
        found = gfxBuildGameRows(packs, games[sel - 1], false);
        inGame = true; sel = 0; list.Reset();
      } else if (input.kind == RowInput::Choose) {
        const GfxPack &p = packAt(sel); PackSel &s = selByRel[p.rulesRel];
        if (p.presets.empty()) s.enabled = !s.enabled;
        else openPackPanel(p, s);
      } else if (input.kind == RowInput::Button && input.value == BTN_X) {
        if (isDownload(sel))
          showHelpCard("Graphics Packs", "Download latest packs", "Graphics pack update",
                       "Downloads the latest community graphics-pack bundle. Existing enabled packs and selected presets are preserved when their names still match.",
                       "", "Graphics pack action");
        else if (!inGame)
          showHelpCard("Graphics Packs", games[sel - 1], "Game graphics packs",
                       "Opens every installed graphics pack that matches this game so fixes, enhancements, and presets can be configured.",
                       "", "Graphics pack category");
        else {
          const GfxPack &p = packAt(sel);
          showHelpCard("Graphics Packs", p.name, "Game fix or enhancement",
                       p.description.empty() ? uiText("Configures this graphics pack and its available presets for the selected game.") : p.description,
                       packValue(p, selByRel[p.rulesRel]), "Graphics pack");
        }
      }
    }
    if (railLeaving()) continue;
    g_page();
    const char *confirm = isDownload(sel) ? "Download" : inGame && packAt(sel).presets.empty() ? "Change" : "Open";
    drawPageHints({{"A", confirm}, {"X", "Info"}, {"B", "Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static SDL_Texture *loadScaledTexture(const std::string &path,int width,int height,bool preserveAspect) {
  if(width<1||height<1) return nullptr;
  const float scale=g_uiScale>0.0f?g_uiScale:1.0f;
  int pixelWidth=std::max(1,(int)std::lround(width*scale));
  int pixelHeight=std::max(1,(int)std::lround(height*scale));
  SDL_Surface *source=IMG_Load(path.c_str());
  if(!source) return nullptr;
  if(preserveAspect){
    const SDL_Rect fitted=fitArtworkRect(source->w,source->h,{0,0,pixelWidth,pixelHeight});
    pixelWidth=fitted.w;pixelHeight=fitted.h;
  }
  SDL_Surface *scaled=SDL_CreateRGBSurfaceWithFormat(0,pixelWidth,pixelHeight,32,SDL_PIXELFORMAT_RGBA32);
  if(!scaled){ SDL_FreeSurface(source); return nullptr; }
  SDL_BlendMode blend=SDL_BLENDMODE_NONE;
  SDL_GetSurfaceBlendMode(source,&blend);
  SDL_SetSurfaceBlendMode(source,SDL_BLENDMODE_NONE);
  bool ok=SDL_BlitScaled(source,nullptr,scaled,nullptr)==0;
  SDL_SetSurfaceBlendMode(source,blend);
  SDL_FreeSurface(source);
  if(!ok){ SDL_FreeSurface(scaled); return nullptr; }
  SDL_Texture *texture=SDL_CreateTextureFromSurface(g_ren,scaled);
  SDL_FreeSurface(scaled);
  if(texture) SDL_SetTextureBlendMode(texture,SDL_BLENDMODE_BLEND);
  return texture;
}

static bool pickIcon(Game &g, char *outPath, size_t outSize) {
  std::string base = std::string(DATA_DIR) + "/forwarders", tmp = base + "/iconpick";
  mkdir(base.c_str(),0777); mkdir(tmp.c_str(),0777);
  if(DIR*d=opendir(tmp.c_str())){ struct dirent*e; while((e=readdir(d))) if(e->d_name[0]!='.') remove((tmp+"/"+std::string(e->d_name)).c_str()); closedir(d); }
  std::vector<std::string> paths; struct stat st;
  if(!g.iconPath.empty() && stat(g.iconPath.c_str(),&st)==0) paths.push_back(g.iconPath);
  { std::string cp=existingCoverPath(g); if(stat(cp.c_str(),&st)==0) paths.push_back(cp); }
  std::string key=steamGridDbKey();
  if(!key.empty()){
    int nf=0;
    if(!runCancellableNetworkTask("Choose an icon","Fetching icons from SteamGridDB...",
       [&](const std::atomic_bool &cancel){ nf=griddb_fetch_icons(key,g.title,tmp,14,&cancel); })) return false;
    for(int i=0;i<nf;i++){ char p[300]; snprintf(p,sizeof(p),"%s/gicon_%d.png",tmp.c_str(),i); paths.push_back(p); }
  }
  if(paths.empty()){ toastStatic("No icon found - add a SteamGridDB key or download a cover first"); return false; }
  const int n=(int)paths.size();
  const int cols=std::max(1,std::min(n,5)),rows=(n+cols-1)/cols;
  const SDL_FRect area{ui::Margin(),ui::TOP+8,SW-ui::Margin()*2,SH-ui::TOP-ui::FOOTER_HEIGHT-30};
  const float gap=24,cell=std::max(72.f,std::min({200.f,(area.w-(cols-1)*gap)/cols,(area.h-(rows-1)*gap)/rows}));
  const float x0=area.x+(area.w-cols*cell-(cols-1)*gap)/2,y0=area.y+std::max(0.f,(area.h-rows*cell-(rows-1)*gap)/2);
  std::vector<SDL_FRect> cells;
  for(int i=0;i<n;i++) cells.push_back({x0+i%cols*(cell+gap),y0+i/cols*(cell+gap),cell,cell});
  std::vector<SDL_Texture*> tex(n,nullptr);
  for(int i=0;i<n;i++) tex[i]=loadScaledTexture(paths[i],(int)cell,(int)cell);
  int sel=0, chosen=-1; bool done=false; beginScreenFx();
  while(!done){
    if (!beginUiFrame()) { done=true; break; }
    SDL_Event e; navRepeat();
    while(pollUiEvent(e)){ pumpStick(e);
      int tx=0,ty=0; const TouchKind touch=touchFeed(e,&tx,&ty);
      if(touch==TOUCH_SCROLL_UP) sel=std::min(n-1,sel+cols);
      if(touch==TOUCH_SCROLL_DOWN) sel=std::max(0,sel-cols);
      if(touch==TOUCH_TAP){
        if(ty<ui::TOP-8) done=true;
        for(int i=0;i<n;i++) if(ui::Contains(cells[i],(float)tx,(float)ty)){ sel=chosen=i; done=true; }
      }
      if(e.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(e.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: sel=(sel+1)%n; break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  sel=(sel+n-1)%n; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  sel=ui::Nearest(cells,sel,2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:    sel=ui::Nearest(cells,sel,-2); break;
        case BTN_CONFIRM: chosen=sel; done=true; break;
        case BTN_CANCEL:  done=true; break;
      }
    }
    drawPageFrame(uiText("Choose an icon"), g.title);
    for(int i=0;i<n;i++){
      if(i==sel) ui::Ring(cells[i],16);
      ui::Round(cells[i],16,ui::TILE);
      if(tex[i]) ui::Picture(tex[i],cells[i],16,true);
      else ui::Line(cells[i],"?",32,ui::SOFT,0);
    }
    drawFooterHints({{"A","Use icon"},{"B","Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
  for(auto t:tex) if(t) SDL_DestroyTexture(t);
  if(chosen>=0 && chosen<n){ snprintf(outPath,outSize,"%s",paths[chosen].c_str()); return true; }
  return false;
}

static void forwarderWizard(Game &g) {
#if defined(__SWITCH2__)
  // No HOME Menu shortcuts on the Switch 2 (no ns, ncm or spl under kaiHEN): say so before asking for details.
  (void)g;
  modalMessageStatic("Shortcut unavailable",{"HOME Menu shortcuts are not available on the Switch 2."});
  return;
#endif
  const SDL_FRect content=contentPanel();
  const SDL_FRect iconPanel{ui::Margin(),ui::TOP,300,300};
  const std::vector<SDL_FRect> rects={iconPanel,{content.x,content.y,content.w,92},{content.x,content.y+104,content.w,92},
                                      {content.x,content.y+216,content.w,84}};
  const int isz=260;
  char name[256]; snprintf(name,sizeof(name),"%s",g.title.c_str());
  char author[128]; snprintf(author,sizeof(author),"%s","naga");
  char icon[300]={0};
  { struct stat st; std::string cp=existingCoverPath(g);
    if(stat(cp.c_str(),&st)==0) snprintf(icon,sizeof(icon),"%s",cp.c_str());
    else if(!g.iconPath.empty() && stat(g.iconPath.c_str(),&st)==0) snprintf(icon,sizeof(icon),"%s",g.iconPath.c_str()); }
  SDL_Texture *iconTex = icon[0] ? loadScaledTexture(icon,isz,isz) : nullptr;
  int sel=3; bool done=false; beginScreenFx();
  const PageScope page([&]{
    drawPageFrame(uiText("Create HOME shortcut"), g.title);
    ui::Panel(rects[0],sel==0);
    const SDL_FRect picture{iconPanel.x+20,iconPanel.y+20,(float)isz,(float)isz};
    if(iconTex) ui::Picture(iconTex,picture,14,true);
    else { ui::Round(picture,14,ui::FAINT); ui::Line(picture,tr("Icon"),22,ui::SOFT,0); }
    const auto field=[&](int index,const char *label,const char *value){
      const SDL_FRect &rect=rects[index];
      ui::Panel(rect,sel==index);
      ui::Line({rect.x+28,rect.y+14,rect.w-90,24},tr(label),17,ui::SOFT);
      ui::Line({rect.x+28,rect.y+40,rect.w-90,36},value,23,ui::INK,-1,sel==index,true);
      ui::Symbol(ui::Icon::Edit,rect.x+rect.w-36,rect.y+rect.h/2,28,ui::SOFT);
    };
    field(1,"Name",name);
    field(2,"Author",author);
    ui::Button(rects[3],tr("Create shortcut"),sel==3,ui::INK,ui::Icon::Home);
  });

  auto edit=[&](const char *hdr, char *buf, size_t sz){
    char b[256];
    if(promptText(hdr, buf, b, sizeof(b)) && b[0] && sz){
      size_t len=std::min(strlen(b),sz-1);
      memcpy(buf,b,len);
      buf[len]=0;
    }
  };
  auto build=[&](){
    if(!icon[0]){ toastStatic("Pick an icon first"); return; }
    showStatus(uiText("Creating HOME shortcut"),g.title);
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    char err[256]={0}; bool ok=forwarder_create(g.key,g.legacyKey,name,author,icon,err,sizeof(err));
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    if(ok){ toastStatic("HOME shortcut installed"); done=true; }
    else modalMessageStatic("Shortcut failed", { std::string(err[0]?err:"Unknown error") });
    beginScreenFx();
  };
  auto activate=[&](){
    if(sel==0){ char p[300]; if(pickIcon(g,p,sizeof(p))){ snprintf(icon,sizeof(icon),"%s",p); if(iconTex)SDL_DestroyTexture(iconTex); iconTex=loadScaledTexture(icon,isz,isz); } beginScreenFx(); }
    else if(sel==1) edit(tr("Shortcut name"), name, sizeof(name));
    else if(sel==2) edit(tr("Author"), author, sizeof(author));
    else build();
  };

  while(!done){
    if (!beginUiFrame()) { done=true; break; }
    SDL_Event e; navRepeat();
    while(!done&&pollUiEvent(e)){
      pumpStick(e);
      int tx=0,ty=0;
      if(touchFeed(e,&tx,&ty)==TOUCH_TAP){
        if(ty<ui::TOP-8) done=true;
        for(int index=0;index<(int)rects.size();index++)
          if(ui::Contains(rects[index],(float)tx,(float)ty)){ sel=index; activate(); break; }
        continue;
      }
      if(e.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(e.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  sel=ui::Nearest(rects,sel,-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: sel=ui::Nearest(rects,sel,1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:    if(sel>1) sel--; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  if(sel>0&&sel<3) sel++; break;
        case BTN_CONFIRM: activate(); break;
        case BTN_CANCEL:  done=true; break;
      }
    }
    g_page();
    drawFooterHints({{"A",sel==3?"Create shortcut":"Edit"},{"B","Back"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
  if(iconTex) SDL_DestroyTexture(iconTex);
}

static void showTitleIdUnavailable(const char *title,const Game &game) {
  std::vector<std::string> lines;
  if(!game.titleIdError.empty()) lines.push_back(game.titleIdError);
  else lines.push_back(uiText("The title ID could not be read from this game's metadata."));
  std::string extension=game.file.substr(game.file.find_last_of('.')==std::string::npos?game.file.size():game.file.find_last_of('.'));
  std::transform(extension.begin(),extension.end(),extension.begin(),[](unsigned char c){ return (char)std::tolower(c); });
  if(extension==".wud"||extension==".wux"||extension==".iso")
    lines.push_back(uiText("Add the disc key to Cemu/keys.txt or place a .key beside the game."));
  lines.push_back("");
  lines.push_back(uiText("Rescan the game folders after correcting the file or key."));
  modalMessage(tr(title),lines);
}

static void clearShaderCaches(const Game &g) {
  if (!g.titleId) {
    showTitleIdUnavailable("Shader caches unavailable",g);
    return;
  }

  static const char *formats[] = {
    "/cache/shaderCache/driver/vk/%016llx.bin",
    "/cache/shaderCache/driver/deko3d/%016llx",
    "/cache/shaderCache/driver/deko3d/v1",
    "/cache/shaderCache/precompiled/%016llx_spirv.bin",
    "/cache/shaderCache/precompiled/%016llx_gl.bin",
    "/cache/shaderCache/precompiled/%016llx_air.bin",
    "/cache/shaderCache/transferable/%016llx_shaders.bin",
    "/cache/shaderCache/transferable/%016llx_mtlshaders.bin",
    "/cache/shaderCache/transferable/%016llx_vkpipeline.bin",
    "/cache/shaderCache/transferable/%016llx_mtlpipeline.bin",
  };
  std::vector<std::string> paths;
  for (const char *format : formats) {
    char suffix[256];
    int length = snprintf(suffix, sizeof(suffix), format, (unsigned long long)g.titleId);
    if (length > 0 && (size_t)length < sizeof(suffix)) {
      std::string path = std::string(DATA_DIR) + suffix;
      if (regularFileExists(path) || directoryExists(path)) paths.emplace_back(std::move(path));
    }
  }
  if (paths.empty()) {
    toastStatic("No shader caches found");
    return;
  }
  if (!confirmBoxStatic("Clear shader caches?", {
        g.title, "", "Cemu will rebuild them the next time the game runs."
      }, "Clear"))
    return;

  int failed = 0;
  for (const auto &path : paths)
    if (!removeTreeInternal(path))
      failed++;
  if (failed) {
    modalMessageStatic("Cache cleanup failed", {
      std::to_string(failed) + " cache file(s) could not be removed."
    });
  } else {
    toastStatic("Shader caches cleared");
  }
}

static bool gameFolderDeletable(const std::string &path,std::string &reason){
  if(filesystemRoot(path)){ reason="That path is a drive root."; return false; }
  if(!directoryIsTitle(path)){
    reason="No code folder or title.tmd here, so this is not a game folder.";
    return false;
  }
  const std::string normalized=normalizeLocationPath(path);
  for(const std::string &source:loadGameSources())
    if(normalizeLocationPath(source)==normalized){
      reason="This is a configured game folder. Remove it from Game folders first.";
      return false;
    }
  return true;
}

static void measureTree(const std::string &path,size_t &files,uint64_t &bytes){
  DIR *dir=opendir(path.c_str());
  if(!dir) return;
  struct dirent *entry;
  while((entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    const std::string child=join(path,entry->d_name);
    struct stat info{};
    if(lstat(child.c_str(),&info)!=0) continue;
    if(S_ISDIR(info.st_mode)) measureTree(child,files,bytes);
    else { files++; bytes+=(uint64_t)info.st_size; }
  }
  closedir(dir);
}

// The picture of a game's card: its background, or else its cover out of focus.
static ui::Card gameCard(Game &game){
  g_cover_budget=std::max(g_cover_budget,2);
  ensureCover(game,true);
  queueCoverDecode(game,true,true);
  if(game.background) game.backgroundUse=++g_coverUseSerial;
  for(SDL_Texture *texture:{game.cover,game.background}) if(texture){
    SDL_SetTextureAlphaMod(texture,255); SDL_SetTextureColorMod(texture,255,255,255);
  }
  static const char *regions[]={"","USA","EUR","JPN"};
  ui::Card card;
  card.background=game.background;
  card.cover=game.cover;
  card.caption="Wii U";
  card.title=game.title;
  card.detail=game.region>0&&game.region<4?regions[game.region]:"";
  card.missing=tr("NO COVER");
  return card;
}

static void drawGameBadges(const Game &game,const SDL_FRect &picture,bool card);

// The large card, the tiles beside it, and the row below. The last one, Delete, is on the right.
enum GameMenuItem { MENU_LAUNCH, MENU_SETTINGS, MENU_FAVORITE, MENU_COVER, MENU_PACKS, MENU_RENAME, MENU_SHORTCUT, MENU_CONTENT,
                    MENU_CLEAR_SHADERS, MENU_CLEAR_SETTINGS, MENU_DELETE, MENU_COUNT };
static std::vector<ui::Tile> gameMenuItems(const Game &game,bool graphicPacksDownloaded){
  const bool favorite=g_favorites.count(game.key)!=0;
  return {{ui::Icon::Play,ui::INK,tr("Launch"),""},
          {ui::Icon::Settings,ui::BLUE,tr("Game settings"),tr(game.hasCfg?"This game":"Global settings")},
          {ui::Icon::Star,ui::ORANGE,tr("Favorite"),tr(favorite?"On":"Off"),favorite},
          {ui::Icon::Image,ui::VIOLET,tr("Cover settings"),""},
          {ui::Icon::Wrench,ui::GREEN,tr(graphicPacksDownloaded?"Graphics packs":"Download graphics packs"),""},
          {ui::Icon::Edit,ui::INK,tr("Rename game"),""},
          {ui::Icon::Home,ui::INK,tr("Create HOME shortcut"),""},
          {ui::Icon::Disc,ui::INK,tr("Manage installed content"),""},
          {ui::Icon::Broom,ui::INK,tr("Clear shader caches"),""},
          {ui::Icon::Reset,ui::INK,tr("Clear game settings"),""},
          {ui::Icon::Delete,ui::RED,tr("Delete game"),""}};
}

static std::vector<SDL_FRect> gameMenuRects(const std::vector<ui::Tile> &items,int selection){
  constexpr float large=580,gap=18,height=452,pill=60,pillGap=12;
  const float left=ui::Margin(),room=SW-left*2,tileWidth=(room-large-gap*2)/2,tileHeight=(height-gap)/2;
  std::vector<SDL_FRect> rects{{left,ui::TOP,large,height}};
  for(int index=0;index<4;index++)
    rects.push_back({left+large+gap+index%2*(tileWidth+gap),ui::TOP+index/2*(tileHeight+gap),tileWidth,tileHeight});
  // Labels that don't fit are only shown on the selected button. Delete keeps its label the longest.
  std::vector<float> widths;
  float total=-pillGap,widest=0;
  for(int index=MENU_RENAME;index<MENU_COUNT;index++){
    widths.push_back(ui::PillWidth(items[index].label));
    total+=widths.back()+pillGap;
  }
  const int count=(int)widths.size();
  for(int step=0;step<count&&total+widest>room;step++){
    const int index=step+1<count?count-2-step:count-1;
    widest=std::max(widest,widths[index]-pill);
    total-=widths[index]-pill;
    if(MENU_RENAME+index!=selection) widths[index]=pill;
  }
  float x=left;
  for(int index=0;index<count;index++){
    rects.push_back({index+1==count?SW-left-widths[index]:x,ui::TOP+height+20,widths[index],pill});
    x+=widths[index]+pillGap;
  }
  return rects;
}
static void drawGameMenu(Game &game,int selection,bool graphicPacksDownloaded){
  const auto items=gameMenuItems(game,graphicPacksDownloaded);
  const auto rects=gameMenuRects(items,selection);
  char titleId[24];
  snprintf(titleId,sizeof(titleId),"  %016llX",(unsigned long long)game.titleId);
  drawPageFrame(game.title,uiText("Game menu"),game.titleId?uiText("Title ID")+titleId:uiText("Title ID unavailable"));
  ui::Card card=gameCard(game);
  card.action=tr("Launch");
  drawGameBadges(game,ui::DrawCard(rects[0],card,selection==MENU_LAUNCH),true);
  for(int index=1;index<MENU_COUNT;index++){
    if(index<MENU_RENAME) ui::DrawTile(rects[index],items[index],selection==index);
    else ui::DrawPill(rects[index],items[index],selection==index);
  }
}

static int perGameMenu(Game &g) {
  int sel=MENU_LAUNCH;
  std::string gp = std::string(GAMECFG_DIR) + "/" + g.key + ".ini";
  const std::string downloadedPacksVersion=std::string(GRAPHICPACKS_DIR)+"/downloadedGraphicPacks/version.txt";
  bool graphicPacksDownloaded=regularFileExists(downloadedPacksVersion);
  storeLoad(g_game, gp.c_str());
  const PageScope page([&]{ drawGameMenu(g,sel,graphicPacksDownloaded); });
  beginScreenFx();
  for(;;){
    if (!beginUiFrame()) return 0;
    SDL_Event e;
    navRepeat();
    while(pollUiEvent(e)){
      pumpStick(e);
      const auto rects=gameMenuRects(gameMenuItems(g,graphicPacksDownloaded),sel);
      int tx=0,ty=0;
      if(touchFeed(e,&tx,&ty)==TOUCH_TAP){
        if(ty<ui::TOP-8) return 0;
        for(int i=0;i<MENU_COUNT;i++) if(ui::Contains(rects[i],(float)tx,(float)ty)){
          sel=i;
          SDL_Event a; memset(&a,0,sizeof(a)); a.type=SDL_CONTROLLERBUTTONDOWN; a.cbutton.button=BTN_CONFIRM; SDL_PushEvent(&a);
          break;
        }
        continue;
      }
      if(e.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(e.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_UP: sel=ui::Nearest(rects,sel,-2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: sel=ui::Nearest(rects,sel,2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: sel=ui::Nearest(rects,sel,-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: sel=ui::Nearest(rects,sel,1); break;
        case BTN_CANCEL: return 0;
        case BTN_CONFIRM:
          if(sel==MENU_LAUNCH) return 1;
          else if(sel==MENU_SETTINGS){
            g_active=&g_game;
            runSettingsRoot(g.title.c_str());
            g_active=&g_global;
            mkdir(GAMECFG_DIR,0777);
            storeSave(g_game, gp.c_str());
            g.hasCfg = !g_game.kv.empty();
          }
          else if(sel==MENU_PACKS){
            if(!graphicPacksDownloaded){
              const int result=downloadLatestGraphicPacks();
              if(result==GFX_OK||result==GFX_UPTODATE)
                graphicPacksDownloaded=regularFileExists(downloadedPacksVersion);
            }
            else if (g.titleId) gfxPackScreen(g.titleId);
            else showTitleIdUnavailable("Graphics packs unavailable",g);
          }
          else if(sel==MENU_RENAME){
            char buf[128];
            if(promptTextStatic("Rename game", g.title.c_str(), buf, sizeof(buf))){
              g.title = buf;
              storeSet(g_titles, g.key.c_str(), buf);
              storeSave(g_titles, TITLES_INI);
            }
          }
          else if(sel==MENU_COVER) coverSettings(g);
          else if(sel==MENU_SHORTCUT) forwarderWizard(g);
          else if(sel==MENU_CONTENT){
            if (!g.titleId) showTitleIdUnavailable("Installed content unavailable",g);
            else if (installedContentScreen(g.titleId) && g.path.empty()) return 2;
          }
          else if(sel==MENU_CLEAR_SHADERS) clearShaderCaches(g);
          else if(sel==MENU_CLEAR_SETTINGS&&confirmBoxStatic("Clear game settings?",{"This game's settings return to the global settings."},"Clear")){
            g_game.kv.clear(); remove(gp.c_str()); g.hasCfg=false; toastStatic("Game settings cleared");
          }
          else if(sel==MENU_FAVORITE){
            if(!g_favorites.erase(g.key)) g_favorites.insert(g.key);
            saveLibraryOrganization();
          }
          else if(sel==MENU_DELETE){
            if(g.path.empty()){
              if (installedContentScreen(g.titleId)) return 2;
            }
            else {
              struct stat gameStat{};
              std::string reason;
              if (stat(g.path.c_str(), &gameStat) != 0) {
                modalMessageStatic("Delete failed", { "The selected game no longer exists.", "No metadata was removed." });
              } else if (!S_ISDIR(gameStat.st_mode) && !S_ISREG(gameStat.st_mode)) {
                modalMessageStatic("Delete failed", { "The selected path is not a game file or folder." });
              } else if (S_ISDIR(gameStat.st_mode) && !gameFolderDeletable(g.path, reason)) {
                modalMessageStatic("Delete failed", { uiText(reason.c_str()), g.path });
              } else {
                const bool folder = S_ISDIR(gameStat.st_mode);
                size_t files = 1;
                uint64_t bytes = (uint64_t)gameStat.st_size;
                if (folder) { files = 0; bytes = 0; measureTree(g.path, files, bytes); }
                char counted[96];
                snprintf(counted, sizeof(counted), "%llu file(s), %s",
                         (unsigned long long)files, installedSizeText(bytes).c_str());
                if (confirmBoxStatic("Delete game?", { g.title, g.path, std::string(counted), "",
                                                       "This permanently deletes it from its location.",
                                                       "This cannot be undone." }, "Delete")) {
                  const bool removed = folder ? removeTreeInternal(g.path) : remove(g.path.c_str()) == 0;
                  if (!removed) {
                    modalMessageStatic("Delete failed", { "The game could not be removed.", "No metadata was removed." });
                  } else {
                    fsdevCommitDevice("sdmc");
                    remove(coverPath(g).c_str());
                    remove(backgroundPath(g).c_str());
                    g_favorites.erase(g.key);
                    storeRemovePrefix(g_global,("Artwork/"+g.key+"/").c_str());
                    saveLibraryOrganization();
                    remove(gp.c_str());
                    storeRemove(g_titles, g.key.c_str());
                    storeRemove(g_recent, g.key.c_str());
                    storeSave(g_titles, TITLES_INI);
                    storeSave(g_recent, RECENT_INI);
                    toastStatic("Game deleted");
                    return 2;
                  }
                }
              }
            }
          }
          break;
      }
    }
    g_page();
    drawFooterHints({{"A",sel==MENU_LAUNCH?"Launch":"Select"},{"B","Back"}});
    drawFadeIn();
    SDL_RenderPresent(g_ren);
    waitForNextUiFrame();
  }
}

static void drawSetupProgress(int pct, const char *msg) {
  drawStatus(tr(msg),"",pct/100.0,std::to_string(pct)+"%");
  drawLauncherMark();
  SDL_RenderPresent(g_ren);
}

static bool validNro(const std::string &path, long long expectedSize) {
  struct stat fileStat{};
  if (stat(path.c_str(), &fileStat) != 0 || fileStat.st_size <= 0 ||
      (expectedSize >= 0 && fileStat.st_size != expectedSize)) return false;
  FILE *file = fopen(path.c_str(), "rb");
  if (!file) return false;
  NroStart start{};
  NroHeader header{};
  bool ok = fread(&start, 1, sizeof(start), file) == sizeof(start) &&
            fread(&header, 1, sizeof(header), file) == sizeof(header);
  fclose(file);
  if (!ok || header.magic != NROHEADER_MAGIC ||
      header.size < sizeof(start) + sizeof(header) || header.size > (u64)fileStat.st_size)
    return false;
  for (const auto &segment : header.segments)
    if (segment.file_off > header.size || segment.size > header.size - segment.file_off)
      return false;
  return true;
}

static bool readEmbeddedEmulatorHash(const char *path, std::array<u8, SHA256_HASH_SIZE> &hash,
                                     std::string &text) {
  FILE *file=fopen(path,"rb");
  if(!file) return false;
  char buffer[128];
  const size_t size=fread(buffer,1,sizeof(buffer),file);
  const bool ok=!ferror(file) && feof(file);
  fclose(file);
  if(!ok) return false;
  std::string value=trim(std::string(buffer,size));
  if(value.size()!=SHA256_HASH_SIZE*2) return false;
  auto hex=[](char c)->int {
    if(c>='0'&&c<='9') return c-'0';
    if(c>='a'&&c<='f') return c-'a'+10;
    if(c>='A'&&c<='F') return c-'A'+10;
    return -1;
  };
  static const char digits[]="0123456789abcdef";
  text.clear(); text.reserve(SHA256_HASH_SIZE*2);
  for(size_t i=0;i<SHA256_HASH_SIZE;i++){
    int high=hex(value[i*2]),low=hex(value[i*2+1]);
    if(high<0||low<0) return false;
    hash[i]=(u8)((high<<4)|low);
    text+=digits[high]; text+=digits[low];
  }
  return true;
}

static void cleanupLegacyEmuHosts() {
  static const char *directories[] = {DATA_DIR, EMU_HOST_DIR};
  static const char *filenames[] = {"cemu_vk.nro", "cemu_gl.nro", "cemu_zink.nro"};
  static const char *suffixes[] = {"", ".tmp", ".old"};
  bool changed=false;
  for(const char *directory:directories)
    for(const char *filename:filenames)
      for(const char *suffix:suffixes){
        const std::string path=std::string(directory)+"/"+filename+suffix;
        if(remove(path.c_str())==0) changed=true;
      }
  const std::string oldMarker=std::string(DATA_DIR)+"/.emu_build";
  for(const char *suffix:suffixes){
    const std::string path=oldMarker+suffix;
    if(remove(path.c_str())==0) changed=true;
  }
  if(changed) fsdevCommitDevice("sdmc");
}

struct EmulatorPayload {
  const char *source;
  const char *hash;
  const char *destination;
  const char *marker;
};

static const EmulatorPayload &emulatorPayload(const std::string &renderer) {
#if defined(__SWITCH2__)
  // (the drako3d core keeps the renderer's "deko3d" setting value)
  static const EmulatorPayload unified{EMU_NRO_SRC,EMU_HASH_SRC,EMU_NRO_DST,".emu_core_nx2_build"};
  static const EmulatorPayload deko{"romfs:/emu/cemu_deko3d.nro","romfs:/emu/cemu_deko3d.sha256",
                                    "sdmc:/switch/cemu/.emu/cemu_drako3d_nx2.nro",".emu_drako3d_nx2_build"};
#else
  static const EmulatorPayload unified{EMU_NRO_SRC,EMU_HASH_SRC,EMU_NRO_DST,".emu_core_build"};
  static const EmulatorPayload deko{"romfs:/emu/cemu_deko3d.nro","romfs:/emu/cemu_deko3d.sha256",
                                    "sdmc:/switch/cemu/.emu/cemu_deko3d.nro",".emu_deko3d_build"};
#endif
  return renderer=="deko3d"?deko:unified;
}

static bool ensureEmu(const EmulatorPayload &payload) {
  std::string marker = std::string(DATA_DIR) + "/" + payload.marker;
  const std::string tmp = std::string(payload.destination) + ".tmp";
  const std::string old = std::string(payload.destination) + ".old";
  bool destinationExists=false,oldExists=false,tmpExists=false;
  if(!queryRegularFile(payload.destination,destinationExists) || !queryRegularFile(old,oldExists) ||
     !queryRegularFile(tmp,tmpExists)) return false;
  if (!destinationExists && oldExists) {
    if (validNro(old,-1)) {
      if(rename(old.c_str(),payload.destination)!=0) return false;
      destinationExists=true;
    } else if(remove(old.c_str())!=0) {
      return false;
    }
    oldExists=false;
    fsdevCommitDevice("sdmc");
  } else if (destinationExists && oldExists) {
    if (!validNro(payload.destination, -1) && validNro(old, -1)) {
      if (remove(payload.destination) != 0 || rename(old.c_str(), payload.destination) != 0) return false;
    } else {
      if(remove(old.c_str())!=0) return false;
    }
    fsdevCommitDevice("sdmc");
  }
  if(tmpExists && remove(tmp.c_str())!=0) return false;

  std::array<u8,SHA256_HASH_SIZE> expectedHash{};
  std::string expectedHashText;
  if(!readEmbeddedEmulatorHash(payload.hash,expectedHash,expectedHashText) || !recoverAtomicFile(marker)) return false;

  struct stat sourceStat{};
  if (stat(payload.source, &sourceStat) != 0 || sourceStat.st_size <= 0 || !S_ISREG(sourceStat.st_mode)) return false;
  char cur[80] = {0};
  if (FILE *mf = fopen(marker.c_str(), "r")) { if (!fgets(cur, sizeof(cur), mf)) cur[0] = 0; fclose(mf); }
  struct stat destinationStat{};
  if (trim(cur) == expectedHashText && stat(payload.destination, &destinationStat) == 0 &&
      destinationStat.st_size == sourceStat.st_size && validNro(payload.destination, sourceStat.st_size))
    return true;

  FILE *in = fopen(payload.source, "rb"), *out = fopen(tmp.c_str(), "wb");
  if (!in || !out) {
    if (in) fclose(in);
    if (out) fclose(out);
    remove(tmp.c_str());
    return false;
  }
  static char buf[1 << 20]; size_t n; bool ok = true; long long written = 0; int lastPct = -1;
  Sha256Context hashContext;
  sha256ContextCreate(&hashContext);
  appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
  while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
    if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    sha256ContextUpdate(&hashContext,buf,n);
    written += (long long)n;
    int pct = (int)((unsigned __int128)written * 100 / sourceStat.st_size);
    if (pct != lastPct) {
      if(g_sdlReady){
        if(!beginUiFrame()){ ok=false; break; }
        SDL_Event event; while(pollUiEvent(event)) {}
        if(g_exitRequested){ ok=false; break; }
        drawSetupProgress(pct, "Preparing emulator...");
      }
      lastPct = pct;
    }
  }
  if (ferror(in)) ok = false;
  if (fclose(in) != 0) ok = false;
  if (fflush(out) != 0 || fsync(fileno(out)) != 0) ok = false;
  if (fclose(out) != 0) ok = false;
  appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
  std::array<u8,SHA256_HASH_SIZE> actualHash{};
  sha256ContextGetHash(&hashContext,actualHash.data());
  if (!ok || stat(tmp.c_str(), &destinationStat) != 0 ||
      destinationStat.st_size != sourceStat.st_size || actualHash != expectedHash ||
      !validNro(tmp, sourceStat.st_size)) {
    remove(tmp.c_str());
    return false;
  }
  if (!replaceAtomic(payload.destination, tmp)) {
    remove(tmp.c_str());
    return false;
  }
  return writeAtomicText(marker, expectedHashText + "\n");
}

static std::string libraryTabLabel(int tab){
  static const char *labels[]={"Recent","All games","Favorites"};
  return tab>=0&&tab<libraryTabCount()?uiText(labels[tab]):std::string{};
}

struct LibraryHeaderLayout {
  SDL_FRect bar;
  std::array<SDL_FRect,3> tabs;
  SDL_FRect settings;
};

static LibraryHeaderLayout libraryHeaderLayout(){
  LibraryHeaderLayout layout{};
  float x=ui::Margin()+5;
  for(int tab=0;tab<libraryTabCount();tab++){
    const float width=60+(ui::TextWidth(libraryTabLabel(tab),19)+16)*g_libraryTabOpen[tab];
    layout.tabs[tab]={x,ui::HEADER_TOP+5,width,ui::HEADER_HEIGHT-10};
    x+=width;
  }
  layout.bar={ui::Margin(),ui::HEADER_TOP,x+5-ui::Margin(),ui::HEADER_HEIGHT};
  layout.settings={SW-ui::Margin()-ui::HEADER_HEIGHT,ui::HEADER_TOP,ui::HEADER_HEIGHT,ui::HEADER_HEIGHT};
  return layout;
}

// A tab, the settings (after the tabs), or -1.
static int libraryHeaderHit(int x,int y){
  const LibraryHeaderLayout layout=libraryHeaderLayout();
  if(ui::Contains(layout.settings,(float)x,(float)y)) return libraryTabCount();
  for(size_t index=0;index<layout.tabs.size();index++)
    if(ui::Contains(layout.tabs[index],(float)x,(float)y)) return (int)index;
  return -1;
}

struct GLay { int cols, rows; float cw, chh, gapx, gapy, x0, y0, titleH; };
static GLay gridLayout(){
  GLay g;
  g.gapx=28; g.gapy=16; g.titleH=g_showGameTitles?28:0;
  const float top=ui::TOP+6,availH=SH-ui::FOOTER_HEIGHT-12-top,availW=SW-ui::Margin()*2;
  g.rows=g_gridRows;
  g.cols=g_gridColumns;
  const float maxCoverH=std::max(72.f,(availH-(g.rows-1)*g.gapy)/g.rows-g.titleH);
  const float maxCoverW=(availW-(g.cols-1)*g.gapx)/g.cols;
  g.chh=std::floor(std::min(maxCoverH,maxCoverW*3/2));
  g.cw=std::floor(g.chh*2/3);
  // What is left over a full row goes between its covers, unless that would pull them apart.
  if(g.cols>1) g.gapx+=std::min(24.f,(availW-g.cols*g.cw-(g.cols-1)*g.gapx)/(g.cols-1));
  g.x0=(SW-g.cols*g.cw-(g.cols-1)*g.gapx)/2;
  const float gridH=g.rows*(g.chh+g.titleH)+(g.rows-1)*g.gapy;
  g.y0=top+std::max(0.f,(availH-gridH)/2);
  return g;
}

static SDL_FRect gridRect(const GLay &layout,int row,int column){
  return {layout.x0+column*(layout.cw+layout.gapx),layout.y0+row*(layout.chh+layout.titleH+layout.gapy),layout.cw,layout.chh};
}
static void drawLibraryHeader(){
  const Uint32 now=SDL_GetTicks();
  const float dt=std::min(0.05f,(now-g_libraryAnimationTick)/1000.0f);
  g_libraryAnimationTick=now;
  for(int tab=0;tab<libraryTabCount();tab++){
    const float target=tab==libraryTabIndex()?1.0f:0.0f;
    if(!g_uiAnimations) g_libraryTabOpen[tab]=target;
    else g_libraryTabOpen[tab]+=(target-g_libraryTabOpen[tab])*(1-std::exp(-18*dt));
    if(std::fabs(target-g_libraryTabOpen[tab])<0.004f) g_libraryTabOpen[tab]=target;
    else g_redrawUntil=now+100;
  }
  const LibraryHeaderLayout layout=libraryHeaderLayout();
  ui::Round(layout.bar,ui::HEADER_HEIGHT/2,ui::TILE);
  static const ui::Icon icons[]={ui::Icon::Clock,ui::Icon::Grid,ui::Icon::Star};
  for(int tab=0;tab<libraryTabCount();tab++){
    const SDL_FRect &rect=layout.tabs[tab];
    const bool selected=tab==libraryTabIndex();
    if(selected) ui::Round(rect,rect.h/2,ui::INK);
    const SDL_Color color=selected?ui::ON_INK:ui::SOFT;
    ui::Symbol(icons[tab],rect.x+30,rect.y+rect.h/2,28,color);
    ui::Line({rect.x+52,rect.y,rect.w-60,rect.h},libraryTabLabel(tab),19,color);
  }
  ui::Panel(layout.settings,g_settingsFocused);
  ui::Symbol(ui::Icon::Settings,layout.settings.x+26,layout.settings.y+26,30,ui::INK);
}

// The recent games are shown by seven: one large, and the covers of six beside it.
static constexpr int RECENT_PAGE=7;
static SDL_FRect recentRect(int slot){
  constexpr float top=118,gap=18,height=460;
  const float title=g_showGameTitles?27:0;
  const float coverHeight=std::floor((height-gap)/2-title),coverWidth=std::floor(coverHeight*2/3);
  const float covers=3*coverWidth+2*gap,left=SW-ui::Margin()-covers;
  if(slot==0) return {ui::Margin(),top,left-gap-ui::Margin(),height};
  return {left+(slot-1)%3*(coverWidth+gap),top+(slot-1)/3*((height-gap)/2+gap),coverWidth,coverHeight};
}

static int recentMove(int selection,int direction){
  const int count=(int)g_visibleGames.size(),first=selection/RECENT_PAGE*RECENT_PAGE;
  std::vector<SDL_FRect> rects;
  for(int index=first;index<std::min(count,first+RECENT_PAGE);index++) rects.push_back(recentRect(index-first));
  const int next=first+ui::Nearest(rects,selection-first,direction);
  if(next==selection&&direction==1&&first+RECENT_PAGE<count) return first+RECENT_PAGE;
  if(next==selection&&direction==-1&&first) return first-RECENT_PAGE+3;
  return next;
}

static int gridHitTest(int px,int py,int top,int selection){
  const int n=(int)g_visibleGames.size();
  if(g_libraryView==LibraryView::Recent){
    const int first=selection/RECENT_PAGE*RECENT_PAGE;
    for(int index=first;index<std::min(n,first+RECENT_PAGE);index++)
      if(ui::Contains(recentRect(index-first),(float)px,(float)py)) return index;
    return -1;
  }
  const GLay layout=gridLayout();
  for(int r=0;r<layout.rows;r++) for(int c=0;c<layout.cols;c++){
    const int index=(top+r)*layout.cols+c;
    SDL_FRect rect=gridRect(layout,r,c);
    rect.h+=layout.titleH;
    if(index<n&&ui::Contains(rect,(float)px,(float)py)) return index;
  }
  return -1;
}

static void drawStar(float x,float y,float size,SDL_Color color){
  SDL_Vertex vertices[30];
  for(int i=0;i<10;i++){
    const auto point=[&](int index){
      const float radius=size/2*(index%2?0.45f:1.f),angle=index*6.2831853f/10-1.5707963f;
      return SDL_FPoint{x+std::cos(angle)*radius,y+std::sin(angle)*radius};
    };
    vertices[i*3]={{x,y},color,{0,0}};
    vertices[i*3+1]={point(i),color,{0,0}};
    vertices[i*3+2]={point(i+1),color,{0,0}};
  }
  SDL_RenderGeometry(g_ren,nullptr,vertices,30,nullptr,0);
}

static void drawGameBadges(const Game &game,const SDL_FRect &picture,bool card){
  constexpr SDL_Color back{8,14,26,225};
  const float inset=card?18:picture.w<110?6:10,size=picture.w<110?24:30;
  if(g_showRegionFlags&&game.region>0&&g_flag[game.region]){
    const float width=std::min(36.f,picture.w*.26f);
    const SDL_FRect flag{picture.x+inset,picture.y+inset,width,width*2/3};
    SDL_RenderCopyF(g_ren,g_flag[game.region],nullptr,&flag);
  }
  if(card) return;
  if(g_showCustomSettingsBadges&&game.hasCfg){
    const SDL_FRect badge{picture.x+picture.w-size-inset,picture.y+inset,size,size};
    ui::Round(badge,size/2,back);
    ui::Symbol(ui::Icon::Settings,badge.x+size/2,badge.y+size/2,size*.73f,ui::INK);
  }
  if(g_favorites.count(game.key)){
    const SDL_FRect badge{picture.x+picture.w-size-inset,picture.y+picture.h-size-inset,size,size};
    ui::Round(badge,size/2,back);
    drawStar(badge.x+size/2,badge.y+size/2,size*.6f,ui::ORANGE);
  }
}

static void drawLibraryCover(Game &game,const SDL_FRect &rect,bool selected){
  const float radius=rect.w<110?10:14;
  ensureCover(game,true);
  if(selected) ui::Ring(rect,radius);
  ui::Round(rect,radius,{22,32,52,255});
  if(game.cover){
    const Uint32 elapsed=SDL_GetTicks()-game.coverAt;
    SDL_SetTextureAlphaMod(game.cover,!g_uiAnimations||elapsed>=180?255:(Uint8)(255*elapsed/180));
    SDL_SetTextureColorMod(game.cover,255,255,255);
    ui::Picture(game.cover,rect,radius,false);
  } else ui::Wrapped(rect.x+10,rect.y+rect.h/2-ui::LineHeight(17),rect.w-20,tr("NO COVER"),17,2,ui::SOFT,0);
  drawGameBadges(game,rect,false);
}

static SDL_FRect libraryEmptyActionRect(){ return {SW/2-150.f,SH/2+26.f,300,56}; }

static void drawLibraryEmpty(){
  if(!g_libraryEmptyShown&&(g_libraryScan||g_libraryStoragePending)) return;
  g_libraryEmptyShown=true;
  const char *title=g_libraryView==LibraryView::Recent?"Nothing played yet":
      g_libraryView==LibraryView::Favorites?"No favorites yet":"No games found";
  const char *description=g_libraryView==LibraryView::Recent?"Games you launch appear here, most recent first.":
      g_libraryView==LibraryView::Favorites?"Mark games as favorites from their game menu.":
      "Add game folders in Settings to populate your library.";
  const float width=SW-ui::Margin()*2;
  ui::Line({ui::Margin(),SH/2-90.f,width,44},tr(title),32,ui::INK,0,false,true);
  ui::Line({ui::Margin(),SH/2-36.f,width,30},tr(description),20,ui::SOFT,0);
  const SDL_FRect action=libraryEmptyActionRect();
  ui::Panel(action,!g_settingsFocused);
  ui::Line(action,tr(g_libraryView==LibraryView::All?"Settings":"All games"),20,ui::INK,0);
}

static void drawRecent(int selection){
  const int count=(int)g_visibleGames.size(),first=selection/RECENT_PAGE*RECENT_PAGE;
  for(int index=first;index<std::min(count,first+RECENT_PAGE);index++){
    Game &game=*visibleGame(index);
    const SDL_FRect rect=recentRect(index-first);
    const bool current=index==selection&&!g_settingsFocused;
    if(index==first){
      drawGameBadges(game,ui::DrawCard(rect,gameCard(game),current),true);
      continue;
    }
    drawLibraryCover(game,rect,current);
    if(g_showGameTitles) ui::Line({rect.x-4,rect.y+rect.h+4,rect.w+8,24},game.title,16,current?ui::INK:ui::SOFT,0,current);
  }
  const int pages=(count+RECENT_PAGE-1)/RECENT_PAGE;
  for(int page=0;pages>1&&page<pages;page++)
    ui::Round({SW/2-pages*9.f+page*18,602,10,10},5,page==selection/RECENT_PAGE?ui::INK:SDL_Color{180,197,216,90});
  for(int index=first+RECENT_PAGE;index<std::min(count,first+RECENT_PAGE*2);index++) ensureCover(*visibleGame(index));
}

// The library, without its hints.
static void drawLibrary(int selection,int top){
  g_cover_budget=COVER_REQUEST_BUDGET;
  Game *selected=visibleGame(selection);
  g_backgroundTarget=selected?selected->key:std::string{};
  clearUiBackground();
  if(g_launcherTheme==LauncherTheme::Classic){
    for(int direction:{-1,1}) if(Game *neighbor=visibleGame(selection+direction))
      queueCoverDecode(*neighbor,false,true);
  }
  if(selected) ensureCover(*selected,true);
  const int count=(int)g_visibleGames.size();
  if(count) g_libraryEmptyShown=false;
  drawLibraryHeader();
  if(!count) drawLibraryEmpty();
  else if(g_libraryView==LibraryView::Recent) drawRecent(selection);
  else {
    const GLay layout=gridLayout();
    const int per=layout.cols*layout.rows;
    for(int row=0;row<layout.rows;row++) for(int column=0;column<layout.cols;column++){
      const int index=(top+row)*layout.cols+column;
      if(index>=count) continue;
      Game &game=*visibleGame(index);
      const SDL_FRect rect=gridRect(layout,row,column);
      const bool current=index==selection&&!g_settingsFocused;
      drawLibraryCover(game,rect,current);
      if(g_showGameTitles) ui::Line({rect.x-4,rect.y+rect.h+4,rect.w+8,24},game.title,16,current?ui::INK:ui::SOFT,0,current);
    }
    const int prefetchStart=(selection/per+1)*per;
    for(int index=prefetchStart;index<std::min(count,prefetchStart+per);index++) ensureCover(*visibleGame(index));
  }
  drawUpdateNotification();
}

static void renderGrid(int selection,int top){
  drawLibrary(selection,top);
  std::vector<FootItem> hints{{"A","Open"},{"B","Back"}};
  if(!g_settingsFocused){
    hints={{"A",g_visibleGames.empty()?"Open":"Launch"}};
    if(!g_visibleGames.empty()){
      hints.push_back({"Y","Game menu"});
#if defined(__SWITCH2__)
      hints.push_back({"-","GameShare"});
#endif
    }
    hints.push_back({"+","Settings"});
    hints.push_back({"B","Quit"});
  }
  drawFooterHints(hints);
  drawFadeIn(); SDL_RenderPresent(g_ren);
}

static int gridNav(int sel,int dx,int dy,int cols,int rows,int n){
  if(n<=0) return 0;
  int per=cols*rows, page=sel/per, pos=sel%per, cr=pos/cols, cc=pos%cols;
  auto clamp=[&](int i){ return i>=n? n-1 : (i<0?0:i); };
  if(dx>0){
    if(cc<cols-1 && page*per+cr*cols+cc+1 < n) return page*per+cr*cols+cc+1;
    if((page+1)*per < n) return clamp((page+1)*per + cr*cols);
    return sel;
  }
  if(dx<0){
    if(cc>0) return sel-1;
    if(page>0) return clamp((page-1)*per + cr*cols + (cols-1));
    return sel;
  }
  if(dy>0){
    if(cr<rows-1 && page*per+(cr+1)*cols+cc < n) return page*per+(cr+1)*cols+cc;
    return sel;
  }
  if(dy<0){
    if(cr>0) return sel-cols;
    return sel;
  }
  return sel;
}

static int gridPage(int sel,int dir,int cols,int rows,int n){
  if(n<=0) return 0;
  int per=cols*rows, pos=sel%per, maxpage=(n-1)/per;
  int np=sel/per + dir; if(np<0) np=0; if(np>maxpage) np=maxpage;
  int i=np*per+pos; return i>=n? n-1 : i;
}

static bool ensureDirectory(const char *path) {
  if (mkdir(path, 0777) == 0) return true;
  if (errno != EEXIST) return false;
  struct stat st{};
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void cleanupLauncher() {
#if defined(__SWITCH2__)
  stopJoyConMouse();
#endif
  LauncherUpdate_Shutdown();
  stopGameScan();
  stopCoverDecodeWorker();
  for (auto &game : g_games) {
    releaseGameArtwork(game);
  }
  for (int i = 1; i < 4; i++) {
    if (g_flag[i]) SDL_DestroyTexture(g_flag[i]);
    g_flag[i] = nullptr;
  }
  ui::Shutdown();
  if (g_logo) SDL_DestroyTexture(g_logo);
  g_logo = nullptr;
  if (g_glowTexture) SDL_DestroyTexture(g_glowTexture);
  g_glowTexture = nullptr;
  closeLauncherFonts();
  g_requestedFontType = PlSharedFontType_Total;
  if (g_plReady) plExit();
  g_plReady = false;

  uiAudioShutdown();
  SwitchStorage::Shutdown();
  closeController();
  if (g_ren) SDL_DestroyRenderer(g_ren);
  if (g_win) SDL_DestroyWindow(g_win);
  g_ren = nullptr;
  g_win = nullptr;
  if (g_imgReady) IMG_Quit();
  if (g_ttfReady) TTF_Quit();
  if (g_sdlReady) SDL_Quit();
  g_imgReady = g_ttfReady = g_sdlReady = false;

  if (g_griddbReady) griddb_global_exit();
  g_griddbReady = false;
  if (g_storageSocketReady) socketExit();
  g_storageSocketReady = false;
  if (g_romfsReady) romfsExit();
  g_romfsReady = false;
}

static int startupFailure(const char *message) {
  if (g_sdlReady)
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Cemu Launcher", message, g_win);
  cleanupLauncher();
  return 1;
}

static bool isAppletMode() {
  const AppletType type=appletGetAppletType();
  return type!=AppletType_Application&&type!=AppletType_SystemApplication;
}

static void showLaunchError(SwitchLaunch::Error error) {
  using SwitchLaunch::Error;
  if(error==Error::None) return;
  if(error==Error::AddressSpace36 || error==Error::AddressSpaceUnsupported){
    modalMessageStatic("39-bit forwarder required",{
      std::string(LauncherLocalization::Translate(error==Error::AddressSpace36 ?
        "Cemu NX is running in 36-bit mode." : "This address-space mode is not supported.")),
      "Recreate the forwarder with the built-in applet installer,",
      "or use Sphaira and select a 39-bit address space.",
      "Then launch Cemu from the new HOME Menu shortcut."});
  } else if(error==Error::AddressSpaceUnknown){
    modalMessageStatic("Cannot start game",{
      "Cemu NX could not verify the process address space.",
      "Launch through a 39-bit HOME Menu forwarder."});
  } else if(error==Error::VulkanRequired){
    modalMessageStatic("Vulkan required",{
      "Host memory requires the Vulkan renderer.",
      "Select Vulkan in the launcher graphics settings."});
  } else if(error==Error::HostMemoryUnavailable){
    modalMessageStatic("Host memory unavailable",{
      "Cemu NX could not initialize host memory.",
      "Close Cemu and launch it again from the HOME Menu.",
      "Details: switch/cemu/last-core-error.log"});
  } else {
    modalMessageStatic("Cannot start game",{
      "Cemu NX could not start the game.",
      "Details: switch/cemu/last-core-error.log"});
  }
}

static void runAppletInstaller() {
  enum class State { Ready,Installed,Failed };
  State state=State::Ready;
  std::string error;
  LauncherLocalization::Initialize("system");
  const SDL_FRect box=ui::PopupRect(ui::PopupWidth(900),430);
  const SDL_FRect button{box.x+60,box.y+box.h-64-44,box.w-120,64};
  const auto install=[&]{
    showStatus("Cemu",uiText("Installing..."));
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    char message[256]{}; const bool installed=forwarder_create_launcher(message,sizeof(message));
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    state=installed?State::Installed:State::Failed;
    error=installed?std::string{}:message[0]?std::string(message):uiText("Unknown error");
    beginScreenFx();
  };
  beginScreenFx();
  while(beginUiFrame()){
    SDL_Event event{};
    while(pollUiEvent(event)){
      pumpStick(event);
      int tx=0,ty=0; const TouchKind touch=touchFeed(event,&tx,&ty);
      const bool touched=touch==TOUCH_TAP&&ui::Contains(button,(float)tx,(float)ty);
      const bool confirm=event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CONFIRM;
      if((confirm||touched)&&state==State::Installed) return;
      if(confirm||touched) install();
      else if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL) return;
    }
    const bool installed=state==State::Installed,failed=state==State::Failed;
    clearUiBackground();
    fillRect(0,0,SW,SH,{6,11,21,110});
    ui::Round(box,22,ui::TILE);
    const SDL_Color color=installed?ui::GREEN:failed?ui::RED:ui::BLUE;
    ui::Round({box.x+box.w/2-38,box.y+34,76,76},38,ui::TILE_SELECTED);
    ui::Symbol(installed?ui::Icon::Check:failed?ui::Icon::Info:ui::Icon::Home,box.x+box.w/2,box.y+72,44,color);
    const float x=box.x+60,width=box.w-120;
    ui::Line({x,box.y+126,width,44},tr(installed?"HOME Menu shortcut installed.":failed?"Shortcut failed":
             "Cemu is running in applet mode."),27,ui::INK,0,true,true);
    const std::string detail=installed?uiText("You can close this installer and launch Cemu from HOME."):failed?error:
      uiText("Install a HOME Menu shortcut to run Cemu with full memory and normal performance.");
    ui::Wrapped(x,box.y+182,width,detail,20,4,ui::SOFT,0);
    ui::Button(button,tr(installed?"Exit":failed?"Retry":"Install"),true,ui::INK,installed?ui::Icon::Exit:ui::Icon::Download);
    if(installed) drawFooterHints({{"A","Exit"}});
    else drawFooterHints({{"A",failed?"Retry":"Install"},{"B","Exit"}});
    drawFadeIn(); SDL_RenderPresent(g_ren); waitForNextUiFrame();
  }
}

static void initializeLauncherDefaults() {
  g_active=&g_global;
  saveGameSources({DEF_GAMEDIR});
  for(const Opt &option:S_launcher)
    storeSet(g_global,option.key,option.def);
  storeSet(g_global,"Wrapper/SteamGridDBKey","");
  storeSet(g_global,"Wrapper/Language","system");
  storeSet(g_global,"Wrapper/Renderer",LAUNCHER_DEFAULT_RENDERER);
  storeSet(g_global,"console_language","-1");
  storeSet(g_global,INSTALLED_RELEASE_TAG_KEY,LauncherUpdate_BuiltReleaseTag());
  commitAll();
}

#if defined(__SWITCH2__)
// Minus on a game: it starts with a GameShare session, another console being its GamePad
static bool g_gameShareRequested=false;
#endif

static bool writeLaunchHandoff(const std::vector<CemuKV> &settings,const std::string &renderer,
                              const std::string &gamePath,uint64_t titleId,bool lsfgPrepared) {
  std::string handoff;
  if(!appendHandoffValue(handoff,"timer_shift",cemuKVGet(settings,"TimerShiftFactor","3")) ||
     !appendHandoffValue(handoff,"triple_buffer",cemuKVGet(settings,"TripleBuffer","1")) ||
     !appendHandoffValue(handoff,"cpu_mode",cemuKVGet(settings,"cpuMode","3")) ||
     !appendHandoffValue(handoff,"renderer",renderer) ||
     !appendHandoffValue(handoff,"gamepad_layout",cemuKVGet(settings,"GamePadLayout","off")) ||
     !appendHandoffValue(handoff,"lsfg_enabled",lsfgPrepared?"true":"false") ||
     !appendHandoffValue(handoff,"lsfg_mode",cemuKVGet(settings,"Wrapper/LSFGMode","adaptive")) ||
     !appendHandoffValue(handoff,"lsfg_multiplier",cemuKVGet(settings,"Wrapper/LSFGMultiplier","2")) ||
     !appendHandoffValue(handoff,"lsfg_target_fps",cemuKVGet(settings,"Wrapper/LSFGTargetFps","0")) ||
     !appendHandoffValue(handoff,"lsfg_flow_scale",cemuKVGet(settings,"Wrapper/LSFGFlowScale",LSFG_DEFAULT_FLOW_SCALE)) ||
     !appendHandoffValue(handoff,"lsfg_performance",cemuKVGet(settings,"Wrapper/LSFGPerformance","true")) ||
     !appendHandoffValue(handoff,"mako_scaler",cemuKVGet(settings,"Wrapper/MakoScaler","false")) ||
     !appendHandoffValue(handoff,"mako_scaler_sharpness",cemuKVGet(settings,"Wrapper/MakoScalerSharpness","50")) ||
     !appendHandoffValue(handoff,"mako_smaa",cemuKVGet(settings,"Wrapper/MakoSMAA","false")) ||
#if defined(__SWITCH2__)
     !appendHandoffValue(handoff,"keep_cpu_boost",cemuKVGet(settings,CPU_BOOST_KEY,"false")) ||
     !appendHandoffValue(handoff,"lsfg_fp16",cemuKVGet(settings,"Wrapper/LSFGFp16","false")) ||
     !appendHandoffValue(handoff,"lsfg_120hz",cemuKVGet(settings,"Wrapper/LSFG120Hz","false")) ||
     !appendHandoffValue(handoff,"gameshare",g_gameShareRequested?"1":"0") ||
     !appendHandoffValue(handoff,"gameshare_swap",cemuKVGet(settings,"Wrapper/GameShareSwap","false")) ||
#endif
     !appendHandoffValue(handoff,"audio_backend",cemuKVGet(settings,"Wrapper/AudioBackend","audren")) ||
     !appendHandoffValue(handoff,"usb_skylanders",cemuKVGet(settings,"UsbSkylanders","false")) ||
     !appendHandoffValue(handoff,"usb_infinity",cemuKVGet(settings,"UsbInfinity","false")) ||
     !appendHandoffValue(handoff,"usb_dimensions",cemuKVGet(settings,"UsbDimensions","false")))
    return false;
  if(!gamePath.empty()) {
    if(!appendHandoffValue(handoff,"game",gamePath)) return false;
  } else if(titleId) {
    char gameId[32];
    snprintf(gameId,sizeof(gameId),"id:%016llx",(unsigned long long)titleId);
    if(!appendHandoffValue(handoff,"game",gameId)) return false;
  }
  std::string usbId,physicalId,relative;
  if(!gamePath.empty() && bindMountedUsbPath(gamePath,SwitchStorage::ListUsbLocations(),usbId,physicalId,relative) &&
     (!appendHandoffValue(handoff,"game_usb_id",usbId) || !appendHandoffValue(handoff,"game_usb_relative",relative)))
    return false;
  return writeAtomicText(LAUNCH_HANDOFF,handoff);
}

int main(int argc, char **argv){
#if defined(__SWITCH2__)
  nx2DisplayInit();
#endif
  if(argc>=1 && argv[0] && argv[0][0]){
    g_forwarderSelfPath=argv[0];
    setLauncherPathFromArg(argv[0]);
  }
  std::string positionalForwarderPath;
  if(argc>=2&&argv[1]&&argv[1][0]&&argv[1][0]!='-'){
    const std::string candidate=normalizeLocationPath(argv[1]);
    if(candidate.find(":/")!=std::string::npos) positionalForwarderPath=candidate;
  }
  std::string updateRecoveryError;
  const bool updateRecoveryOk=LauncherUpdate_RecoverInstallation(g_launcherNroPath,updateRecoveryError);
  if (R_FAILED(romfsInit())) return 1;
  g_romfsReady = true;
  detectSystemLanguage();
  storeLoad(g_global,LAUNCHER_INI);

  const auto pendingLaunchError=SwitchLaunch::TakeError();
  const auto addressSpaceError=SwitchLaunch::AddressSpaceError(SwitchAddressSpaceBits());
  const bool allowShortcutAutolaunch=SwitchLaunch::AllowShortcutAutolaunch(
    pendingLaunchError,addressSpaceError,isAppletMode());

  if(!positionalForwarderPath.empty() && allowShortcutAutolaunch){
    const char *directories[]={
      "sdmc:/switch",DATA_DIR,EMU_HOST_DIR,COVERS_DIR,GAMECFG_DIR,DEF_GAMEDIR,
      GAMEPROFILES_DIR,GRAPHICPACKS_DIR,"sdmc:/switch/cemu/cache",
      "sdmc:/switch/cemu/install","sdmc:/switch/cemu/mlc01"
    };
    for(const char *directory:directories) if(!ensureDirectory(directory)){
      cleanupLauncher();
      return 1;
    }
    shareLsfgDll();
    cleanupLegacyEmuHosts();
    if(!updateRecoveryOk){
      cleanupLauncher();
      return 1;
    }

    struct stat configStat{};
    const bool firstRunHeadless=stat(LAUNCHER_INI,&configStat)!=0;
    storeLoad(g_titles,TITLES_INI);
    storeLoad(g_recent,RECENT_INI);
    storeLoad(g_containerTitles,CONTAINER_TITLES_INI);
    storeLoad(g_gameIdentities,GAME_IDENTITIES_INI);
    loadLibraryOrganization();

    if(firstRunHeadless){
      initializeLauncherDefaults();
      if(!storeSave(g_global,LAUNCHER_INI)){
        cleanupLauncher();
        return 1;
      }
    }

    const bool directUsesUsb=isUsbStoragePath(positionalForwarderPath);
    if(directUsesUsb&&!SwitchStorage::InitializeUsb()){
      cleanupLauncher();
      return 1;
    }
    std::vector<SwitchStorage::SmbShare> directShares=loadSmbSharesFromStore();
    const SwitchStorage::SmbShare *directSmbShare=nullptr;
    for(const auto &share:directShares){
      if(pathAtOrBelow(positionalForwarderPath,SwitchStorage::SmbRootPath(share.id))){
        directSmbShare=&share;
        break;
      }
    }
    if(directSmbShare){
      if(R_FAILED(socketInitializeDefault())){
        cleanupLauncher();
        return 1;
      }
      g_storageSocketReady=true;
      std::string error;
      if(!SwitchStorage::MountSmb(*directSmbShare,&error)){
        cleanupLauncher();
        return 1;
      }
    }

    std::vector<std::string> gamePathsHeadless=loadGameSources();
    refreshConfiguredUsbSources(gamePathsHeadless);
    gamePathsHeadless.erase(std::remove_if(gamePathsHeadless.begin(),gamePathsHeadless.end(),
      isUnresolvedUsbSource),gamePathsHeadless.end());

    auto resolveDirectGame=[&](Game &output)->bool{
      const std::string &directPath=positionalForwarderPath;
      struct stat info{};
      const bool exists=SwitchStorage::GetCachedSmbStat(directPath,&info)||stat(directPath.c_str(),&info)==0;
      if(!exists) return false;
      const bool isDirectory=S_ISDIR(info.st_mode);
      const bool isGameDirectory=isDirectory&&directoryIsTitle(directPath);
      const size_t slash=directPath.find_last_of("/\\");
      const std::string file=slash==std::string::npos?directPath:directPath.substr(slash+1);
      if(!isGameDirectory&&(isDirectory||!hasGameExt(file.c_str()))) return false;

      Game game;
      game.file=file;
      game.path=directPath;
      game.storageId=usbStableIdForPath(directPath);
      game.legacyKey=makeGameKey(game.file,directPath);
      game.key=game.legacyKey;
      game.added=(long long)info.st_mtime;
      game.modified=game.added;
      game.fileSize=(long long)info.st_size;

      if(!isDirectory){
        const char *cached=storeGet(g_containerTitles,game.legacyKey.c_str(),"");
        long long size=0,mtime=0;unsigned long long titleId=0,fingerprint=0;int consumed=0;
        const int parsed=sscanf(cached,"%lld,%lld,%llx,%llx%n",&size,&mtime,&titleId,&fingerprint,&consumed);
        if(parsed>=3&&cached[consumed]==0&&size==game.fileSize&&mtime==game.modified&&(titleId>>48)==0x0005){
          game.titleId=(uint64_t)titleId;
          if(parsed==4) game.fingerprint=(uint64_t)fingerprint;
        }
      }
      const auto titleCache=cemu_loadTitleCache(std::string(DATA_DIR)+"/title_list_cache.xml");
      if(!game.titleId) game.titleId=cemu_resolveBaseTitleId(directPath,titleCache,&game.titleIdError);
      if(!isDirectory&&!game.fingerprint) game.fingerprint=fingerprintGameFile(directPath,info);
      if(isDirectory&&!game.fingerprint) game.fingerprint=fingerprintGameDirectory(directPath,game.titleId);

      Store refreshedIdentities=g_gameIdentities;
      std::unordered_set<std::string> usedIdentities,reservedIds,reservedCanonicalPaths;
      for(const KV &entry:refreshedIdentities.kv){
        GameIdentityRecord record;
        if(!parseIdentityRecord(entry,record)||record.retired) continue;
        reservedIds.insert(record.key);
        if(!record.canonicalPath.empty()&&identityPathExists(record))
          reservedCanonicalPaths.insert(record.canonicalPath);
      }
      const std::string canonical=canonicalGamePath(directPath);
      game.key=choosePersistentGameKey(refreshedIdentities,refreshedIdentities,usedIdentities,
                                       reservedIds,reservedCanonicalPaths,game.titleId,
                                       game.fingerprint,identityFormat(directPath,isDirectory),
                                       canonical,directPath);
      g_gameIdentities=std::move(refreshedIdentities);
      if(!storeSave(g_gameIdentities,GAME_IDENTITIES_INI)) return false;
      migrateGameIdentity(game);

      const char *custom=storeGet(g_titles,game.key.c_str(),"");
      if(!custom[0]) custom=storeGet(g_titles,game.legacyKey.c_str(),"");
      game.title=custom[0]?custom:cleanTitle(game.file);
      if(!custom[0]&&nameIsBareTitleId(game.file)){
        std::string cached=cemu_titleNameFromCache(titleCache,game.titleId);
        if(!cached.empty()) game.title=std::move(cached);
      }
      game.region=detectRegion(game.file);
      const char *played=storeGet(g_recent,game.key.c_str(),"");
      if(!played[0]) played=storeGet(g_recent,game.legacyKey.c_str(),"0");
      game.played=atoll(played);
      game.hasCfg=gameFileExists(GAMECFG_DIR,game,".ini")||
                  regularFileExists(std::string(GAMECFG_DIR)+"/"+game.legacyKey+".ini");

      if(!isDirectory&&game.titleId){
        char cached[128];
        snprintf(cached,sizeof(cached),"%lld,%lld,%016llx,%016llx",game.fileSize,game.modified,
                 (unsigned long long)game.titleId,(unsigned long long)game.fingerprint);
        storeSet(g_containerTitles,game.key.c_str(),cached);
        storeSet(g_containerTitles,game.legacyKey.c_str(),cached);
        if(!storeSave(g_containerTitles,CONTAINER_TITLES_INI)) return false;
      }
      output=std::move(game);
      return true;
    };

    Game directGame;
    bool directMatched=false;
    const int attempts=directUsesUsb?100:1;
    for(int attempt=0;attempt<attempts;attempt++){
      if(resolveDirectGame(directGame)){directMatched=true;break;}
      if(directUsesUsb) svcSleepThread(100000000LL);
    }
    if(!directMatched){
      cleanupLauncher();
      return 1;
    }

    recordPlayed(directGame);
    g_active=&g_global;
    commitAll();
    if(!storeSave(g_global,LAUNCHER_INI)||!storeSave(g_recent,RECENT_INI)||!envHasNextLoad()){
      cleanupLauncher();
      return 1;
    }

    std::vector<CemuKV> effective=buildEffectiveSettings(directGame.key);
    const char *configuredRenderer=cemuKVGet(effective,"Wrapper/Renderer",LAUNCHER_DEFAULT_RENDERER);
    const std::string renderer=!strcmp(configuredRenderer,"gl")?"gl":
                               !strcmp(configuredRenderer,"zink")?"zink":
                               !strcmp(configuredRenderer,"deko3d")?"deko3d":"vk";
    const auto &payload=emulatorPayload(renderer);
    const bool haveEmu=ensureEmu(payload);
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    std::vector<CemuGraphicPack> enabledPacks;
    bool configOk=haveEmu&&readEnabledPacks(enabledPacks);
    if(configOk) configOk=cemu_writeSettingsXml(SETTINGS_XML,effective,gamePathsHeadless,enabledPacks);
    if(configOk) configOk=writeInputIni(effective);
    if(configOk&&directGame.titleId)
      configOk=cemu_writeGameProfile(GAMEPROFILES_DIR,directGame.titleId,
                                     directGame.title.c_str(),effective);
    if(configOk){
      const bool lsfgPrepared=(renderer=="vk"||renderer=="deko3d") &&
        !strcmp(cemuKVGet(effective,"Wrapper/LSFGEnabled","false"),"true") &&
        lsfgDllInstalled();
      configOk=writeLaunchHandoff(effective,renderer,directGame.path,directGame.titleId,lsfgPrepared);
    }
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    if(!configOk) remove(LAUNCH_HANDOFF);
    cleanupLauncher();
    if(configOk) envSetNextLoad(payload.destination,payload.destination);
    return configOk?0:1;
  }

  LauncherLocalization::Initialize(isAppletMode()?"system":storeGet(g_global,"Wrapper/Language","system"));
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS,"1");
  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,"linear");
  if(SDL_Init(SDL_INIT_VIDEO|SDL_INIT_GAMECONTROLLER)!=0) return startupFailure("SDL initialization failed.");
  g_sdlReady = true;
  LauncherUpdate_SetWakeCallback([](void*){ wakeUiFromWorker(0x55504454); },nullptr);
  uiAudioInit();
  if(TTF_Init()!=0) return startupFailure("Font initialization failed.");
  g_ttfReady = true;
  const int imageFlags = IMG_INIT_PNG | IMG_INIT_JPG;
  if((IMG_Init(imageFlags) & imageFlags) != imageFlags) return startupFailure("Image initialization failed.");
  g_imgReady = true;
  int windowWidth=1280,windowHeight=720;
  if(appletGetOperationMode()==AppletOperationMode_Console){ windowWidth=1920; windowHeight=1080; }
  g_win=SDL_CreateWindow("Cemu",0,0,windowWidth,windowHeight,SDL_WINDOW_FULLSCREEN);
  if(!g_win) return startupFailure("Could not create the launcher window.");
  g_ren=SDL_CreateRenderer(g_win,-1,SDL_RENDERER_ACCELERATED|SDL_RENDERER_PRESENTVSYNC);
  if(!g_ren) return startupFailure("Could not create the launcher renderer.");
  SDL_RendererInfo rendererInfo{};
  g_presentVsync=SDL_GetRendererInfo(g_ren,&rendererInfo)==0&&
                 (rendererInfo.flags&SDL_RENDERER_PRESENTVSYNC)!=0;
  SDL_SetRenderDrawBlendMode(g_ren,SDL_BLENDMODE_BLEND);
  if(SDL_GetRendererOutputSize(g_ren,&g_outputW,&g_outputH)!=0)
    return startupFailure("Could not query the display size.");
  // Establishes SW/SH (1280x720) and the render scale before anything measures text.
  configureLauncherScale();
  ui::Init({g_ren,drawText,textWidth,textHeight});
  { SDL_Surface *ls=IMG_Load("romfs:/logo.png"); if(ls){ g_logo=SDL_CreateTextureFromSurface(g_ren,ls); SDL_FreeSurface(ls); } }
  makeFlags();

  for(int i=0;i<SDL_NumJoysticks();i++) if(SDL_IsGameController(i)){ openController(i); break; }

  if(R_FAILED(plInitialize(PlServiceType_User))) return startupFailure("System font service initialization failed.");
  g_plReady = true;
  if(!loadLauncherFonts()){
    LauncherLocalization::Initialize("en");
    if(!loadLauncherFonts()) return startupFailure("Could not load the system font.");
  }
  if(isAppletMode()){
    (void)ensureDirectory("sdmc:/switch");
    (void)ensureDirectory(DATA_DIR);
    runAppletInstaller();
    cleanupLauncher();
    return 0;
  }
#if defined(__SWITCH2__)
  applyJoyConMouseSetting();
#endif
  showLaunchError(addressSpaceError!=SwitchLaunch::Error::None?addressSpaceError:pendingLaunchError);
  g_griddbReady = griddb_global_init();
  if(!g_griddbReady && R_SUCCEEDED(socketInitializeDefault())) g_storageSocketReady=true;

  const char *directories[] = {
    "sdmc:/switch", DATA_DIR, EMU_HOST_DIR, COVERS_DIR, GAMECFG_DIR, DEF_GAMEDIR,
    GAMEPROFILES_DIR, GRAPHICPACKS_DIR, "sdmc:/switch/cemu/cache",
    "sdmc:/switch/cemu/install", "sdmc:/switch/cemu/mlc01"
  };
  for (const char *directory : directories)
    if (!ensureDirectory(directory)) return startupFailure("Could not create the Cemu data directories.");
  shareLsfgDll();
  cleanupLegacyEmuHosts();

  if(!updateRecoveryOk)
    modalMessageStatic("Update recovery failed",{updateRecoveryError,"The installed launcher was left unchanged."});

  struct stat bst;
  bool firstRun = (stat(LAUNCHER_INI, &bst) != 0);
  const bool themeMigrated=normalizeLauncherTheme(g_global);
  storeLoad(g_titles, TITLES_INI);
  storeLoad(g_recent, RECENT_INI);
  storeLoad(g_containerTitles, CONTAINER_TITLES_INI);
  storeLoad(g_gameIdentities, GAME_IDENTITIES_INI);
  loadLibraryOrganization();

  if (firstRun) {
    initializeLauncherDefaults();
    storeSave(g_global,LAUNCHER_INI);
  } else {
    bool changed=themeMigrated;
    int columns=atoi(storeGet(g_global,"Wrapper/GridColumns","5"));
    if(columns<3||columns>8){ storeSet(g_global,"Wrapper/GridColumns","5"); changed=true; }
    if(changed) storeSave(g_global,LAUNCHER_INI);
  }
  const std::string fallbackLanguage(LauncherLocalization::Preference());
  LauncherLocalization::Initialize(storeGet(g_global,"Wrapper/Language","system"));
  if(!loadLauncherFonts()){
    LauncherLocalization::Initialize(fallbackLanguage);
    if(!loadLauncherFonts()) return startupFailure("Could not load the system font.");
    storeSet(g_global,"Wrapper/Language",fallbackLanguage.c_str());
    storeSave(g_global,LAUNCHER_INI);
  }
  applyLauncherAppearance();
  uiAudioSetEnabled(strcmp(storeGet(g_global,"Wrapper/UiSounds","true"),"false")!=0);
  startCoverDecodeWorker();
  std::vector<std::string> gamePaths=loadGameSources();
  bool hasUsbSource=hasConfiguredUsbSource(gamePaths)||hasConfiguredUsbBinding();
  std::atomic<bool> storageInitDone{false},storageInitCancel{false};
  std::vector<GameSourceRecord> storageRebound;
  bool storageReboundPersist=false;
  std::thread storageInitWorker;
  SwitchStorage::UsbSnapshot usbSnapshot,storageResolvedSnapshot;
  bool storageIntegrated=false,storageRefreshPending=false,storageMountPending=true;
  bool storageFirstPass=true;
  uint64_t sourceConfigVersion=0,storageRequestVersion=0,storageAppliedVersion=0;
  uint64_t usbGeneration=0;
  SwitchStorage::SetUsbStatusCallback(usbStatusWake,nullptr);
  auto startStorageRefresh=[&](){
    auto records=loadSavedGameSourceRecords();
    auto shares=storageMountPending?loadSmbSharesFromStore():std::vector<SwitchStorage::SmbShare>{};
    const bool initializeUsb=hasUsbSource;
    storageRequestVersion=sourceConfigVersion;
    storageRebound.clear();storageReboundPersist=false;
    storageInitDone=false;storageIntegrated=false;
    storageRefreshPending=false;storageMountPending=false;
    g_libraryStoragePending=true;
    storageInitWorker=std::thread([&,records=std::move(records),shares=std::move(shares),initializeUsb]() mutable {
      if(initializeUsb&&!storageInitCancel.load())
        SwitchStorage::InitializeUsb();
      for(const auto &share:shares){
        if(storageInitCancel.load()) break;
        if(share.autoMount){ std::string error; SwitchStorage::MountSmb(share,&error,&storageInitCancel); }
      }
      storageResolvedSnapshot=SwitchStorage::GetUsbSnapshot();
      if(!storageInitCancel.load())
        storageRebound=resolveGameSourceRecords(std::move(records),storageResolvedSnapshot.locations,
                                               true,&storageReboundPersist);
      storageInitDone=true;
      wakeUiFromWorker(0x53544f52);
    });
  };
  startStorageRefresh();
  startGameScan(localGameSources(gamePaths),true);

  if (!cemu_hasConfiguredDiscKey("sdmc:/switch/cemu/keys.txt"))
    modalMessageStatic("Disc key required", {
      "Cemu/keys.txt does not contain a Wii U disc key.",
      "WUX games cannot be decrypted until a valid key is added.",
      "",
      "Add the key to sdmc:/switch/cemu/keys.txt." });

  int sel=0, top=0, rows=1;
  bool running=true, launch=false,userExit=false;
  std::string launchKey;
  std::string launchPath;
  uint64_t launchTitleId=0;

  auto selectGame = [&](Game &game) {
    if(addressSpaceError!=SwitchLaunch::Error::None){
      showLaunchError(addressSpaceError);
      return;
    }
    recordPlayed(game);
    launchKey = game.key;
    launchPath = game.path;
    launchTitleId = game.titleId;
    launch = true;
    running = false;
  };
#if defined(__SWITCH2__)
  // Minus: the highlighted game with another Nintendo Switch or Switch 2 console as its GamePad
  auto requestGameShare=[&](Game &game){
    const std::string title(LauncherLocalization::Translate("GamePad GameShare"));
    if(!confirmBox(title.c_str(),{game.title,
         std::string(LauncherLocalization::Translate("Play this game with another Nintendo Switch or Nintendo Switch 2 console as the GamePad?")),
         "",
         std::string(LauncherLocalization::Translate("kaiHEN must be running in a game that supports GameShare."))})){
      beginScreenFx(); return;
    }
    g_gameShareRequested=true;
    selectGame(game);
    if(!launch) g_gameShareRequested=false;
  };
#endif
  auto requestExit=[&](){
    if(!confirmBox(LauncherLocalization::Translate("Exit Cemu?").data(),{
         std::string(LauncherLocalization::Translate("Active scans and network operations will be cancelled safely.")),
         std::string(LauncherLocalization::Translate("Return to the HOME Menu?"))})){
      beginScreenFx(); return false;
    }
    userExit=true; running=false; return true;
  };

  bool forwarderRequested=false,forwarderMatched=false;
  std::string forwarderKey;
  for(int ai=allowShortcutAutolaunch?1:argc; ai+1<argc; ai++) if(strcmp(argv[ai],"-g")==0){
    forwarderRequested=true;
    forwarderKey=argv[ai+1];
    if (Game *game = findGameByKey(forwarderKey)){ selectGame(*game); forwarderMatched=true; }
    break;
  }
  if(!forwarderRequested&&g_griddbReady&&
     strcmp(storeGet(g_global,"Wrapper/CheckUpdatesAtBoot","true"),"false")!=0)
    LauncherUpdate_StartCheck(installedReleaseTag());
  bool forwarderPending=forwarderRequested&&!forwarderMatched;
  const Uint32 forwarderDeadline=forwarderPending?SDL_GetTicks()+10000:0;
  std::vector<std::string> pendingMountedSources;
  bool keepLibrarySelection=false;
  auto changeLibraryTab=[&](int tab){
    selectLibraryTab(tab,sel);
    keepLibrarySelection=true; top=0;
  };
  auto rescanLibrary=[&](){
    ++sourceConfigVersion;storageRefreshPending=true;
    startGameScan(localGameSources(gamePaths),true);
    sel=top=0;keepLibrarySelection=false;
  };
  auto openLibrarySettings=[&](){
    const std::vector<std::string> oldPaths=gamePaths;
    const std::string selected=visibleGame(sel)?visibleGame(sel)->key:std::string{};
    g_active=&g_global; runSettingsRoot(nullptr);
    storeSave(g_global,LAUNCHER_INI);
    gamePaths=loadGameSources();
    if(gamePaths!=oldPaths||g_rescanAfterSettings){
      hasUsbSource=hasConfiguredUsbSource(gamePaths)||hasConfiguredUsbBinding();
      storageMountPending=true;
      rescanLibrary();g_rescanAfterSettings=false;
    } else sel=visibleIndexForKey(selected);
    beginScreenFx();
  };
  auto activateLibraryEmpty=[&](){
    if(g_libraryView==LibraryView::All) openLibrarySettings();
    else changeLibraryTab(1);
    g_settingsFocused=false;
  };
  auto activateLibraryHeader=[&](int item){
    if(item<libraryTabCount()) changeLibraryTab(item);
    else openLibrarySettings();
    g_settingsFocused=false;
  };
  auto pageLibrary=[&](int direction){
    const GLay layout=gridLayout();
    const int count=(int)g_visibleGames.size();
    if(g_libraryView==LibraryView::Recent) sel=gridPage(sel,direction,RECENT_PAGE,1,count);
    else sel=gridPage(sel,direction,layout.cols,layout.rows,count);
    keepLibrarySelection=true; g_settingsFocused=false;
  };
  const PageScope libraryPage([&]{
    const GLay layout=gridLayout();
    drawLibrary(sel,sel/(layout.cols*layout.rows)*layout.rows);
  });

  while(running && beginUiFrame()){
    if(g_libraryScan){
      std::string selectedKey;
      if(keepLibrarySelection&&sel>=0&&sel<(int)g_visibleGames.size())
        selectedKey=g_visibleGames[sel]->key;
      pumpGameScan();
      sel=keepLibrarySelection?0:lastPlayedIndex();
      if(!selectedKey.empty())
        for(int index=0;index<(int)g_visibleGames.size();index++)
          if(g_visibleGames[index]->key==selectedKey){ sel=index; break; }
    }
    if(!g_libraryScan&&!pendingMountedSources.empty()){
      startGameScan(std::move(pendingMountedSources),false);
      pendingMountedSources.clear();
    }
    if(sel>=(int)g_visibleGames.size()) sel=std::max(0,(int)g_visibleGames.size()-1);
    if(storageInitDone.load()&&!storageIntegrated){
      if(storageInitWorker.joinable()) storageInitWorker.join();
      storageIntegrated=true;
      if(storageRequestVersion!=sourceConfigVersion||
         storageResolvedSnapshot.generation!=SwitchStorage::UsbStatusGeneration()){
        storageRefreshPending=true;
      } else {
        const std::string selected=visibleGame(sel)?visibleGame(sel)->key:std::string{};
        const auto &nextSnapshot=storageResolvedSnapshot;
        std::unordered_map<std::string,std::string> previousPaths,nextPaths;
        for(const auto &location:usbSnapshot.locations) previousPaths[location.id]=pathIdentity(location.path);
        for(const auto &location:nextSnapshot.locations) nextPaths[location.id]=pathIdentity(location.path);
        std::unordered_set<std::string> invalidated,needsScan;
        for(const auto &entry:previousPaths){
          const auto current=nextPaths.find(entry.first);
          if(current==nextPaths.end()||current->second!=entry.second) invalidated.insert(entry.first);
          if(current!=nextPaths.end()&&current->second!=entry.second) needsScan.insert(entry.first);
        }
        for(const auto &entry:nextPaths) if(!previousPaths.count(entry.first)) needsScan.insert(entry.first);
        if(!storageFirstPass&&nextSnapshot.generation!=usbSnapshot.generation&&
           invalidated.empty()&&needsScan.empty()){
          for(const std::string &source:gamePaths){
            const std::string id=usbStableIdForPath(source,nextSnapshot.locations);
            if(!id.empty()){ invalidated.insert(id); needsScan.insert(id); }
          }
        }
        removeGamesFromUsbDevices(invalidated);
        const std::vector<std::string> previousSources=gamePaths;
        gamePaths.clear();
        for(const auto &record:storageRebound)
          if(!record.runtimePath.empty()) gamePaths.push_back(record.runtimePath);
        if(storageReboundPersist){
          persistGameSourceRecords(storageRebound);
          storeSave(g_global,LAUNCHER_INI);
        }
        cacheGameSourceRecords(storageRebound,nextSnapshot.generation);
        const bool rescanMounted=storageFirstPass||storageAppliedVersion!=sourceConfigVersion;
        std::unordered_set<std::string> queuedSources;
        for(const std::string &source:pendingMountedSources) queuedSources.insert(pathIdentity(source));
        for(const std::string &source:gamePaths){
          if(isUnresolvedUsbSource(source)||
             (!isUsbStoragePath(source)&&source.rfind("cemusmb_",0)!=0)) continue;
          const std::string identity=pathIdentity(source);
          const bool appeared=std::none_of(previousSources.begin(),previousSources.end(),
            [&](const std::string &previous){ return pathIdentity(previous)==identity; });
          const std::string id=usbStableIdForPath(source,nextSnapshot.locations);
          if(!rescanMounted&&!appeared&&(id.empty()||!needsScan.count(id))) continue;
          if(queuedSources.insert(identity).second) pendingMountedSources.push_back(source);
        }
        usbSnapshot=std::move(storageResolvedSnapshot);
        usbGeneration=usbSnapshot.generation;
        storageFirstPass=false;storageAppliedVersion=sourceConfigVersion;
        storageRefreshPending=false;
        sel=visibleIndexForKey(selected);top=0;
        if(forwarderPending) if(Game *game=findGameByKey(forwarderKey)){
          selectGame(*game);
          forwarderPending=false;
        }
      }
      storageRebound.clear();
    }
    if(hasUsbSource){
      const uint64_t generation=SwitchStorage::UsbStatusGeneration();
      if(generation!=usbGeneration){
        usbGeneration=generation;
        storageRefreshPending=true;
      }
    }
    if(storageIntegrated&&storageRefreshPending) startStorageRefresh();
    if(forwarderPending&&SDL_TICKS_PASSED(SDL_GetTicks(),forwarderDeadline)){
      forwarderPending=false;
      modalMessageStatic("Game not found",{"The shortcut's game is not in the current library.","","Reconnect its storage or update the game folders."});
      running=false;
    }
    if(!running) break;
    if(forwarderPending){
      SDL_Event event;
      while(pollUiEvent(event)){
        pumpStick(event);
        if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL){
          running=false;
          break;
        }
      }
      if(!running) break;
      if(Game *game=findGameByKey(forwarderKey)){
        selectGame(*game);
        forwarderPending=false;
        break;
      }
      renderUsbForwarderWait();
      waitForNextUiFrame();
      continue;
    }
    SDL_Event event; navRepeat();
    while(running&&pollUiEvent(event)){
      pumpStick(event);
      const GLay layout=gridLayout();
      const int cols=layout.cols;
      rows=layout.rows;
      const int count=(int)g_visibleGames.size();
      sel=count?std::clamp(sel,0,count-1):0;
      top=count?(sel/(cols*rows))*rows:0;
      if(event.type==SDL_CONTROLLERAXISMOTION&&
         (event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERLEFT||event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERRIGHT)){
        const size_t trigger=event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERLEFT?0:1;
        const bool pressed=event.caxis.value>18000;
        if(pressed&&!g_libraryTriggers[trigger]) pageLibrary(trigger?1:-1);
        g_libraryTriggers[trigger]=pressed;
        continue;
      }
      int tx=0,ty=0;
      const TouchKind touch=touchFeed(event,&tx,&ty);
      if(touch==TOUCH_SWIPE_L||touch==TOUCH_SWIPE_R){
        const int direction=touch==TOUCH_SWIPE_L?1:-1;
        if(g_touch.y0<88) changeLibraryTab((libraryTabIndex()+direction+libraryTabCount())%libraryTabCount());
        else pageLibrary(direction);
        continue;
      }
      if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN){
        const int step=(touch==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps;
        if(count) sel=std::clamp(sel+step*(g_libraryView==LibraryView::Recent?1:cols),0,count-1);
        g_settingsFocused=false; keepLibrarySelection=true;
        continue;
      }
      if(touch==TOUCH_TAP){
        keepLibrarySelection=true;
        const int header=libraryHeaderHit(tx,ty);
        if(header>=0){ activateLibraryHeader(header); continue; }
        {
          if(!count&&ui::Contains(libraryEmptyActionRect(),(float)tx,(float)ty)){ activateLibraryEmpty(); continue; }
          const int hit=gridHitTest(tx,ty,top,sel);
          if(hit>=0){
            if(hit==sel&&!g_settingsFocused) selectGame(*visibleGame(sel));
            else sel=hit;
            g_settingsFocused=false;
          }
        }
        continue;
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      keepLibrarySelection=true;
      switch(event.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: {
          const int direction=event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_LEFT?-1:1;
          if(g_settingsFocused||!count) break;
          if(g_libraryView==LibraryView::Recent) sel=recentMove(sel,direction);
          else sel=gridNav(sel,direction,0,cols,rows,count);
          break;
        }
        case SDL_CONTROLLER_BUTTON_DPAD_UP: {
          const int previous=sel;
          if(count&&!g_settingsFocused) sel=g_libraryView==LibraryView::Recent?recentMove(sel,-2):gridNav(sel,0,-1,cols,rows,count);
          if(sel==previous) g_settingsFocused=true;
          break;
        }
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
          if(g_settingsFocused) g_settingsFocused=false;
          else if(count) sel=g_libraryView==LibraryView::Recent?recentMove(sel,2):gridNav(sel,0,1,cols,rows,count);
          break;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
          changeLibraryTab((libraryTabIndex()+libraryTabCount()-1)%libraryTabCount());
          break;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
          changeLibraryTab((libraryTabIndex()+1)%libraryTabCount());
          break;
        case BTN_CONFIRM:
          if(g_settingsFocused){ openLibrarySettings(); g_settingsFocused=false; }
          else if(count) selectGame(*visibleGame(sel));
          else activateLibraryEmpty();
          break;
        case SDL_CONTROLLER_BUTTON_START: openLibrarySettings(); g_settingsFocused=false; break;
        case BTN_Y:
          if(!g_settingsFocused) if(Game *game=visibleGame(sel)){
            const std::string selectedKey=game->key;
            const int result=perGameMenu(*game);
            if(result==1) selectGame(*game);
            else if(result==2) rescanLibrary();
            else { applySort(); sel=visibleIndexForKey(selectedKey); }
            beginScreenFx();
          }
          break;
#if defined(__SWITCH2__)
        case SDL_CONTROLLER_BUTTON_BACK:
          if(!g_settingsFocused) if(Game *game=visibleGame(sel)) requestGameShare(*game);
          break;
#endif
        case BTN_CANCEL:
          if(g_settingsFocused) g_settingsFocused=false;
          else requestExit();
          break;
      }
    }
    const GLay layout=gridLayout();
    const int count=(int)g_visibleGames.size();
    sel=count?std::clamp(sel,0,count-1):0;
    top=count?(sel/(layout.cols*layout.rows))*layout.rows:0;
    pollUpdateNotification();
    g_libraryStoragePending=!storageIntegrated||storageRefreshPending||!pendingMountedSources.empty();
    renderGrid(sel,top);
    waitForNextUiFrame(g_libraryScan!=nullptr||g_libraryStoragePending);
  }
  if(userExit){
    auto renderClosing=[&](){
      showStatus(uiText("Closing Cemu..."),uiText("Finishing background operations safely."));
    };
    renderClosing();
    SwitchStorage::SetUsbStatusCallback(nullptr,nullptr);
    storageInitCancel=true;
    if(g_libraryScan) g_libraryScan->cancel=true;
    Uint32 nextFrame=SDL_GetTicks()+100;
    while((g_libraryScan&&!g_libraryScan->done.load())||!storageInitDone.load()){
      SDL_PumpEvents();
      if(SDL_TICKS_PASSED(SDL_GetTicks(),nextFrame)){ renderClosing(); nextFrame=SDL_GetTicks()+100; }
      if(!appletMainLoop()) break;
      svcSleepThread(16000000);
    }
  }
  storageInitCancel=true;
  if(storageInitWorker.joinable()) storageInitWorker.join();
  stopGameScan();

  g_active=&g_global;
  if(launch) commitAll();
  storeSave(g_global, LAUNCHER_INI);
  storeSave(g_recent, RECENT_INI);

  bool willChain = false;
  const char *launchNro=EMU_NRO_DST;
  if(launch && envHasNextLoad()){
    std::vector<CemuKV> eff = buildEffectiveSettings(launchKey);
    const char *configuredRenderer=cemuKVGet(eff,"Wrapper/Renderer",LAUNCHER_DEFAULT_RENDERER);
    const std::string renderer=!strcmp(configuredRenderer,"gl") ? "gl" :
                               !strcmp(configuredRenderer,"zink") ? "zink" :
                               !strcmp(configuredRenderer,"deko3d") ? "deko3d" : "vk";
    const auto &payload=emulatorPayload(renderer);
    const bool haveEmu=ensureEmu(payload);
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);

    std::vector<CemuGraphicPack> enabledPacks;
    bool configOk = haveEmu && readEnabledPacks(enabledPacks);
    std::vector<std::string> mountedGamePaths;
    for(const std::string &path:gamePaths)
      if(!isUnresolvedUsbSource(path)) mountedGamePaths.push_back(path);
    if (configOk) configOk = cemu_writeSettingsXml(SETTINGS_XML, eff, mountedGamePaths, enabledPacks);
    if (configOk) configOk = writeInputIni(eff);
    if(configOk && launchTitleId){
      const char *gname = "";
      for(auto &g:g_games) if(g.key==launchKey){ gname=g.title.c_str(); break; }
      configOk = cemu_writeGameProfile(GAMEPROFILES_DIR, launchTitleId, gname, eff);
    }
    if (configOk) {
      bool lsfgPrepared = (renderer=="vk"||renderer=="deko3d") &&
                          !strcmp(cemuKVGet(eff,"Wrapper/LSFGEnabled","false"),"true");
      if (lsfgPrepared && !lsfgDllInstalled()) {
        lsfgPrepared = false;
        modalMessageStatic("LSFG disabled for this launch", {
          "Lossless.dll was not found at",
          "sdmc:/config/lsfg/Lossless.dll"
        });
      }
      configOk=writeLaunchHandoff(eff,renderer,launchPath,launchTitleId,lsfgPrepared);
    }
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    if(configOk){ willChain=true; launchNro=payload.destination; }
    else {
      remove(LAUNCH_HANDOFF);
      if (!haveEmu) {
        modalMessageStatic("Emulator setup failed", {
          "The embedded Cemu core could not be prepared.",
          "The SD card may be full or write-protected.",
          "Free some space and try launching the game again."
        });
      } else {
        modalMessageStatic("Launch configuration failed", {
          "Cemu configuration could not be updated safely.",
          "The previous settings were preserved.",
          "Check free SD space and file permissions."
        });
      }
    }
  }

  cleanupLauncher();

  if(willChain) envSetNextLoad(launchNro,launchNro);
  return 0;
}
