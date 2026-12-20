// SDL3 frontend for the NC1020 emulator.
//
// Usage: nc1020 [--scale N] [--data DIR] [--screenshot MS FILE]
//
// --scale sets the initial window size (default: fits the display).
// --screenshot runs for MS milliseconds, writes the rendered window to FILE
// (BMP) and exits without saving; it is meant for automated checks, e.g.
// with SDL_VIDEO_DRIVER=dummy. It ignores the saved settings and is silent.
//
// DIR (default: current directory) must contain obj_lu.bin and nc1020.fls.
// The running machine is kept in DIR/nc1020.sts + DIR/nc1020.fls; if there is
// no state file, the machine boots straight into 黄金英雄坛说. Save slots live
// in DIR/slots/. Settings (theme, pixel grid, sound, slot, fullscreen) are
// kept in settings.ini in SDL's per-user preference directory.

#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "nc1020.h"

namespace {

constexpr int kScreenWidth = 160;
constexpr int kScreenHeight = 80;
// Share of the display's usable area the window may take by default.
constexpr float kDefaultWindowShare = 0.6f;
// Longest stretch of emulated time run in one go; avoids a huge catch-up
// after the process was suspended.
constexpr uint64_t kMaxCatchUpNs = 100 * 1000000ull;
// Real time budget per frame spent emulating while fast-forwarding.
constexpr uint64_t kFastForwardBudgetNs = 12 * 1000000ull;
// Wall time without flash writes before an autosave.
constexpr uint64_t kAutosaveDelayNs = 1000 * 1000000ull;
// How long an on-screen message stays up.
constexpr uint64_t kToastNs = 2000 * 1000000ull;
constexpr uint64_t kStartupToastNs = 4000 * 1000000ull;
constexpr int kSlotCount = 9;

// Audio: the beeper is rendered as mono float samples.
constexpr int kSampleRate = 48000;
constexpr int kSamplesPerMs = kSampleRate / 1000;
constexpr float kVolume = 0.2f;
// Audio queued ahead of the device: primed when the queue runs dry, and
// trimmed if it grows (e.g. the frame rate hiccuped).
constexpr int kAudioPrimeMs = 30;
constexpr int kAudioMaxQueuedMs = 120;

// LCD color themes (XRGB8888).
struct Theme {
  const char* name;
  uint32_t on;          // lit pixel
  uint32_t off;         // unlit pixel
  uint32_t background;  // around the screen
};
constexpr Theme kThemes[] = {
    {"lcd", 0xFF232B1C, 0xFFB4C29A, 0xFF4A5240},
    {"classic", 0xFF000000, 0xFFFFFFFF, 0xFF202020},
    {"blue", 0xFF0E1D3A, 0xFF8FC0EC, 0xFF1E3050},
    {"amber", 0xFF3A1E00, 0xFFF0B040, 0xFF2A1A08},
    {"night", 0xFFE8E8E8, 0xFF101010, 0xFF000000},
};
constexpr int kThemeCount = sizeof(kThemes) / sizeof(kThemes[0]);

// NC1020 keypad matrix codes (row = code & 7, column = code >> 3).
enum : uint8_t {
  kKeyHome = 0x08,  // main screen
  kKeyApps = 0x0E,  // 应用程序
  kKeyPower = 0x0F,
  kKeyF1 = 0x10,
  kKeyF2 = 0x11,
  kKeyF3 = 0x12,
  kKeyF4 = 0x13,
  kKeyO = 0x18,
  kKeyL = 0x19,
  kKeyUp = 0x1A,
  kKeyDown = 0x1B,
  kKeyP = 0x1C,
  kKeyEnter = 0x1D,
  kKeyPageDown = 0x1E,
  kKeyRight = 0x1F,
  kKeyQ = 0x20,  // Q W E R T Y U I = 0x20..0x27
  kKeyA = 0x28,  // A S D F G H J K = 0x28..0x2F
  kKeyZ = 0x30,  // Z X C V B N M = 0x30..0x36
  kKeyPageUp = 0x37,
  kKeyHelp = 0x38,  // 求助
  kKeyShift = 0x39,
  kKeyCapsLock = 0x3A,
  kKeyEsc = 0x3B,  // 跳出
  kKey0 = 0x3C,
  kKeyPeriod = 0x3D,
  kKeyEquals = 0x3E,
  kKeyLeft = 0x3F,
};

struct KeyBinding {
  SDL_Keycode sdl;
  uint8_t nc1020;
};

// Keyboard bindings: every NC1020 key sits on the PC key with the same
// label. Keys pressed together with Ctrl (Cmd on macOS) are frontend
// commands instead and never reach the machine.
constexpr KeyBinding kKeyBindings[] = {
    {SDLK_UP, kKeyUp},
    {SDLK_DOWN, kKeyDown},
    {SDLK_LEFT, kKeyLeft},
    {SDLK_RIGHT, kKeyRight},
    {SDLK_PAGEUP, kKeyPageUp},
    {SDLK_PAGEDOWN, kKeyPageDown},
    {SDLK_RETURN, kKeyEnter},
    {SDLK_KP_ENTER, kKeyEnter},
    {SDLK_ESCAPE, kKeyEsc},
    {SDLK_F1, kKeyF1},
    {SDLK_F2, kKeyF2},
    {SDLK_F3, kKeyF3},
    {SDLK_F4, kKeyF4},
    {SDLK_HOME, kKeyHome},
    {SDLK_END, kKeyApps},
    {SDLK_TAB, kKeyHelp},
    {SDLK_LSHIFT, kKeyShift},
    {SDLK_RSHIFT, kKeyShift},
    {SDLK_CAPSLOCK, kKeyCapsLock},
    {SDLK_0, kKey0},
    {SDLK_KP_0, kKey0},
    {SDLK_PERIOD, kKeyPeriod},
    {SDLK_EQUALS, kKeyEquals},
    {SDLK_Q, kKeyQ + 0},
    {SDLK_W, kKeyQ + 1},
    {SDLK_E, kKeyQ + 2},
    {SDLK_R, kKeyQ + 3},
    {SDLK_T, kKeyQ + 4},
    {SDLK_Y, kKeyQ + 5},
    {SDLK_U, kKeyQ + 6},
    {SDLK_I, kKeyQ + 7},
    {SDLK_O, kKeyO},
    {SDLK_P, kKeyP},
    {SDLK_A, kKeyA + 0},
    {SDLK_S, kKeyA + 1},
    {SDLK_D, kKeyA + 2},
    {SDLK_F, kKeyA + 3},
    {SDLK_G, kKeyA + 4},
    {SDLK_H, kKeyA + 5},
    {SDLK_J, kKeyA + 6},
    {SDLK_K, kKeyA + 7},
    {SDLK_L, kKeyL},
    {SDLK_Z, kKeyZ + 0},
    {SDLK_X, kKeyZ + 1},
    {SDLK_C, kKeyZ + 2},
    {SDLK_V, kKeyZ + 3},
    {SDLK_B, kKeyZ + 4},
    {SDLK_N, kKeyZ + 5},
    {SDLK_M, kKeyZ + 6},
};

// Frontend keys without a modifier (no NC1020 key uses them).
constexpr SDL_Keycode kHelpKey = SDLK_SLASH;          // "?"
constexpr SDL_Keycode kFastForwardKey = SDLK_GRAVE;  // hold
constexpr SDL_Keycode kFullscreenKey = SDLK_F11;      // also Alt+Enter, Ctrl+F
// Digits 1-9 pick the save slot.

// Ctrl/Cmd + key commands.
enum class Command {
  kNone,
  kSaveSlot,
  kLoadSlot,
  kUndo,
  kRestart,
  kTheme,
  kGrid,
  kSound,
  kFullscreen,
  kPower,
  kQuit,
};
struct CommandBinding {
  SDL_Keycode sdl;
  Command command;
};
constexpr CommandBinding kCommandBindings[] = {
    {SDLK_S, Command::kSaveSlot}, {SDLK_L, Command::kLoadSlot},
    {SDLK_Z, Command::kUndo},     {SDLK_R, Command::kRestart},
    {SDLK_T, Command::kTheme},    {SDLK_G, Command::kGrid},
    {SDLK_B, Command::kSound},    {SDLK_F, Command::kFullscreen},
    {SDLK_P, Command::kPower},    {SDLK_Q, Command::kQuit},
};

struct ButtonBinding {
  SDL_GamepadButton button;
  uint8_t nc1020;
};

// Gamepad bindings, by button position (SOUTH is A on Xbox, B on Nintendo).
// The left stick also works as arrows, the right trigger fast-forwards and
// Guide opens the help.
constexpr ButtonBinding kButtonBindings[] = {
    {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kKeyRight},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kKeyLeft},
    {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kKeyDown},
    {SDL_GAMEPAD_BUTTON_DPAD_UP, kKeyUp},
    {SDL_GAMEPAD_BUTTON_SOUTH, kKeyEnter},
    {SDL_GAMEPAD_BUTTON_EAST, kKeyEsc},
    {SDL_GAMEPAD_BUTTON_WEST, kKeyF1},
    {SDL_GAMEPAD_BUTTON_NORTH, kKeyF4},
    {SDL_GAMEPAD_BUTTON_START, kKeyHome},
    {SDL_GAMEPAD_BUTTON_BACK, kKeyApps},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kKeyPageUp},
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kKeyPageDown},
};
// Stick deflection that presses / releases an arrow (with hysteresis).
constexpr int kStickPress = SDL_JOYSTICK_AXIS_MAX / 2;
constexpr int kStickRelease = SDL_JOYSTICK_AXIS_MAX / 3;

constexpr const char* kHelpLines[] = {
    "NC1020 keys are the same PC keys:",
    "  letters 0 . =  Tab Shift Caps Esc",
    "  Enter F1-F4 arrows PgUp PgDn",
    "  Home main screen    End apps",
    "  Ctrl+P power",
    "1-9 slot   Ctrl+S save   Ctrl+L load",
    "Ctrl+Z undo last load or restart",
    "Ctrl+R restart into the game",
    "Ctrl+T theme  Ctrl+G grid  Ctrl+B snd",
    "F11 fullscr  Backquote(hold) fast-fwd",
    "Ctrl+Q save and quit",
    "Cmd works as Ctrl on macOS.",
    "Pad: Guide help, RT fast-forward",
    "          (any key closes this)",
};
// Text area the help needs, in 8x8 characters (with a margin).
constexpr int kHelpColumns = 40;
constexpr int kHelpRows = 16;

// Cold boot -> 应用程序 -> select 黄金英雄坛说 -> launch. Each key is held
// for kMacroHoldMs: the game auto-repeats keys held for ~150ms or longer.
struct MacroStep {
  uint8_t key;  // 0 = no key, just wait
  uint32_t wait_ms;
};
constexpr uint32_t kMacroHoldMs = 100;
constexpr MacroStep kBootGameMacro[] = {
    {0, 3000},          // boot to the calendar screen
    {kKeyApps, 1000},   // 应用程序
    {kKeyEnter, 3000},  // select 黄金英雄坛说
    {kKeyEnter, 3000},  // launch it
};

struct Settings {
  int theme = 0;
  bool grid = true;
  bool sound = true;
  int slot = 1;
  bool fullscreen = false;
};

struct App {
  SDL_Window* window = nullptr;
  SDL_Renderer* renderer = nullptr;
  SDL_Texture* texture = nullptr;
  SDL_AudioStream* audio = nullptr;
  std::string states_path;
  std::string slots_dir;
  std::string settings_path;  // empty = don't persist settings
  Settings settings;
  bool emulator_ready = false;
  bool show_help = false;
  bool redraw = true;  // re-convert the LCD even if it did not change
  bool fast_forward = false;
  bool trigger_fast_forward = false;
  bool power_held = false;
  int stick_x = 0;  // left stick as arrows: -1, 0, 1
  int stick_y = 0;
  std::string toast;
  uint64_t toast_until_ns = 0;
  uint64_t last_ns = 0;
  uint64_t pending_ns = 0;
  uint64_t screenshot_at_ns = 0;  // 0 = no screenshot requested
  // Autosave: the game's own 存档 only changes the emulated flash in memory,
  // so write flash+state to disk once the game has stopped writing flash.
  uint32_t seen_nor_writes = 0;
  bool nor_dirty = false;
  uint64_t nor_changed_ns = 0;
  std::string screenshot_path;
  // Beeper rendering.
  bool beeper_level = false;
  float dc_in = 0, dc_out = 0;  // DC-blocking filter state
  std::vector<float> samples;
  uint8_t lcd[kScreenWidth * kScreenHeight / 8] = {};
  uint32_t pixels[kScreenWidth * kScreenHeight] = {};
};

bool FileExists(const std::string& path) {
  SDL_PathInfo info;
  return SDL_GetPathInfo(path.c_str(), &info) && info.type == SDL_PATHTYPE_FILE;
}

SDL_AppResult Fail(const std::string& message) {
  SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s", message.c_str());
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "NC1020", message.c_str(), nullptr);
  return SDL_APP_FAILURE;
}

// ---- Settings

void LoadSettings(App& app) {
  size_t size = 0;
  char* data = static_cast<char*>(SDL_LoadFile(app.settings_path.c_str(), &size));
  if (!data) return;
  std::string text(data, size);
  SDL_free(data);
  size_t pos = 0;
  while (pos < text.size()) {
    size_t end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(pos, end - pos);
    pos = end + 1;
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string key = line.substr(0, eq);
    std::string value = line.substr(eq + 1);
    while (!value.empty() && (value.back() == '\r' || value.back() == ' ')) value.pop_back();
    if (key == "theme") {
      for (int i = 0; i < kThemeCount; ++i) {
        if (value == kThemes[i].name) app.settings.theme = i;
      }
    } else if (key == "grid") {
      app.settings.grid = value == "1";
    } else if (key == "sound") {
      app.settings.sound = value == "1";
    } else if (key == "slot") {
      int slot = std::atoi(value.c_str());
      if (slot >= 1 && slot <= kSlotCount) app.settings.slot = slot;
    } else if (key == "fullscreen") {
      app.settings.fullscreen = value == "1";
    }
  }
}

void SaveSettings(const App& app) {
  if (app.settings_path.empty()) return;
  const Settings& s = app.settings;
  std::string text = std::string("theme=") + kThemes[s.theme].name + "\n" +
                     "grid=" + (s.grid ? "1" : "0") + "\n" +
                     "sound=" + (s.sound ? "1" : "0") + "\n" +
                     "slot=" + std::to_string(s.slot) + "\n" +
                     "fullscreen=" + (s.fullscreen ? "1" : "0") + "\n";
  if (!SDL_SaveFile(app.settings_path.c_str(), text.data(), text.size())) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Cannot write %s: %s",
                 app.settings_path.c_str(), SDL_GetError());
  }
}

// ---- Small helpers

// Shows a short message on screen (ASCII only: SDL's debug font).
void Toast(App& app, const std::string& text, uint64_t duration_ns = kToastNs) {
  SDL_Log("%s", text.c_str());
  app.toast = text;
  app.toast_until_ns = SDL_GetTicksNS() + duration_ns;
}

// Releases every NC1020 key, e.g. when the window loses focus and the
// key-up events would go elsewhere.
void ReleaseAllKeys(App& app) {
  for (const KeyBinding& binding : kKeyBindings) wqx::SetKey(binding.nc1020, false);
  for (const ButtonBinding& binding : kButtonBindings) wqx::SetKey(binding.nc1020, false);
  if (app.power_held) wqx::SetKey(kKeyPower, false);
  app.power_held = false;
  app.stick_x = app.stick_y = 0;
  app.fast_forward = false;
  app.trigger_fast_forward = false;
}

void ToggleFullscreen(App& app) {
  bool fullscreen = !(SDL_GetWindowFlags(app.window) & SDL_WINDOW_FULLSCREEN);
  SDL_SetWindowFullscreen(app.window, fullscreen);
}

// ---- Emulation and sound

// Turns the beeper edges of the last time slice into `ms` worth of samples.
// Each sample is the share of its period the speaker was on (a box filter,
// which keeps aliasing of the ~4 kHz tones down), then DC-blocked.
void RenderBeeper(App& app, uint32_t ms) {
  size_t count = 0;
  const wqx::BeeperEdge* edges = wqx::BeeperEdges(&count);
  size_t first = app.samples.size();
  app.samples.resize(first + ms * kSamplesPerMs);
  constexpr double kCyclesPerSample = static_cast<double>(wqx::kCpuHz) / kSampleRate;
  bool level = app.beeper_level;
  size_t next = 0;
  for (size_t i = first; i < app.samples.size(); ++i) {
    double start = (i - first) * kCyclesPerSample;
    double end = start + kCyclesPerSample;
    double t = start, on = 0;
    while (next < count && edges[next].cycle < end) {
      double at = std::max<double>(edges[next].cycle, t);
      if (level) on += at - t;
      t = at;
      level = edges[next].level;
      ++next;
    }
    if (level) on += end - t;
    float in = static_cast<float>(on / kCyclesPerSample);
    app.dc_out = in - app.dc_in + 0.995f * app.dc_out;
    app.dc_in = in;
    app.samples[i] = app.dc_out * kVolume;
  }
  app.beeper_level = wqx::BeeperLevel();
}

void FlushAudio(App& app) {
  if (!app.audio || app.samples.empty()) return;
  constexpr int kBytesPerMs = kSamplesPerMs * sizeof(float);
  int queued = SDL_GetAudioStreamQueued(app.audio);
  if (queued > kAudioMaxQueuedMs * kBytesPerMs) {
    SDL_ClearAudioStream(app.audio);
    queued = 0;
  }
  if (queued == 0) {
    // Ran dry: queue a little silence so frame jitter doesn't cause gaps.
    std::vector<float> silence(kAudioPrimeMs * kSamplesPerMs, 0.0f);
    SDL_PutAudioStreamData(app.audio, silence.data(), silence.size() * sizeof(float));
  }
  SDL_PutAudioStreamData(app.audio, app.samples.data(), app.samples.size() * sizeof(float));
  app.samples.clear();
}

// Runs the machine in real time, producing sound.
void Emulate(App& app, uint32_t ms) {
  wqx::RunTimeSlice(ms, false);
  if (app.audio && app.settings.sound) {
    RenderBeeper(app, ms);
  } else {
    app.beeper_level = wqx::BeeperLevel();
  }
}

// Runs the machine without sound (fast-forward, boot macro).
void EmulateSilently(App& app, uint32_t ms) {
  wqx::RunTimeSlice(ms, false);
  app.beeper_level = wqx::BeeperLevel();
}

void BootIntoGame(App& app) {
  wqx::ColdBoot();
  for (const MacroStep& step : kBootGameMacro) {
    if (step.key) {
      wqx::SetKey(step.key, true);
      EmulateSilently(app, kMacroHoldMs);
      wqx::SetKey(step.key, false);
    }
    EmulateSilently(app, step.wait_ms);
  }
}

// ---- Saving

// Flash and state are always written and loaded as a pair: the OS caches
// filesystem pointers in RAM, so a state file restored with a different
// flash file makes the game's own 存档 fail.
void SaveAll(App& app, const char* message = "Saved") {
  if (wqx::SaveNC1020()) {
    SDL_Log("Saved flash and state to %s", app.states_path.c_str());
    if (message) Toast(app, message);
  } else {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Saving flash/state failed");
    Toast(app, "SAVE FAILED - see the log", kToastNs * 3);
  }
  app.seen_nor_writes = wqx::NorWriteCount();
  app.nor_dirty = false;
}

void AutosaveIfFlashChanged(App& app, uint64_t now) {
  uint32_t writes = wqx::NorWriteCount();
  if (writes != app.seen_nor_writes) {
    app.seen_nor_writes = writes;
    app.nor_dirty = true;
    app.nor_changed_ns = now;
  } else if (app.nor_dirty && now - app.nor_changed_ns >= kAutosaveDelayNs) {
    SaveAll(app, "Game saved");
  }
}

// Slot "1".."9", or "undo" (the machine as it was before the last load or
// restart).
std::string SlotBase(const App& app, const std::string& name) {
  return app.slots_dir + "slot" + name;
}
std::string SlotStates(const App& app, const std::string& name) {
  return SlotBase(app, name) + ".sts";
}
std::string SlotFlash(const App& app, const std::string& name) {
  return SlotBase(app, name) + ".fls";
}

bool SlotExists(const App& app, const std::string& name) {
  return FileExists(SlotStates(app, name)) && FileExists(SlotFlash(app, name));
}

bool SaveToSlot(const App& app, const std::string& name) {
  SDL_CreateDirectory(app.slots_dir.c_str());
  return wqx::SaveNC1020To(SlotStates(app, name), SlotFlash(app, name));
}

// The loaded machine replaces the running one, so write it to the live
// files right away.
bool LoadFromSlot(App& app, const std::string& name) {
  if (!wqx::LoadNC1020From(SlotStates(app, name), SlotFlash(app, name))) return false;
  ReleaseAllKeys(app);
  SaveAll(app, nullptr);
  return true;
}

// "Slot 3: 12-20 16:40" / "Slot 3: empty".
std::string DescribeSlot(const App& app, int slot) {
  std::string name = std::to_string(slot);
  SDL_PathInfo info;
  if (!SlotExists(app, name) || !SDL_GetPathInfo(SlotStates(app, name).c_str(), &info)) {
    return "Slot " + name + ": empty";
  }
  SDL_DateTime dt;
  if (!SDL_TimeToDateTime(info.modify_time, &dt, true)) return "Slot " + name;
  char text[64];
  SDL_snprintf(text, sizeof(text), "Slot %d: %04d-%02d-%02d %02d:%02d", slot, dt.year,
               dt.month, dt.day, dt.hour, dt.minute);
  return text;
}

// Saves the running machine as "undo" before it gets replaced.
bool BackUpForUndo(App& app) {
  if (SaveToSlot(app, "undo")) return true;
  Toast(app, "Cannot write the undo backup", kToastNs * 2);
  return false;
}

// ---- Rendering

void SetDrawColor(SDL_Renderer* renderer, uint32_t xrgb, uint8_t alpha = 255) {
  SDL_SetRenderDrawColor(renderer, (xrgb >> 16) & 0xFF, (xrgb >> 8) & 0xFF, xrgb & 0xFF, alpha);
}

// Draws text at window pixel (x, y) with each font pixel scale x scale big.
void DrawText(SDL_Renderer* renderer, float x, float y, int scale, const char* text) {
  SDL_SetRenderScale(renderer, scale, scale);
  SDL_RenderDebugText(renderer, x / scale, y / scale, text);
  SDL_SetRenderScale(renderer, 1, 1);
}

// A translucent box with text lines in it, (x, y) being its top left.
void DrawTextBox(SDL_Renderer* renderer, float x, float y, int scale,
                 const char* const* lines, int count) {
  constexpr int kChar = SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE;
  const int line_height = kChar + 2;
  size_t columns = 0;
  for (int i = 0; i < count; ++i) columns = std::max(columns, std::strlen(lines[i]));
  float pad = kChar / 2 * scale;
  SDL_FRect box = {x, y, columns * kChar * scale + 2 * pad,
                   (count * line_height - 2) * scale + 2 * pad};
  SDL_SetRenderDrawColor(renderer, 0, 0, 0, 225);
  SDL_RenderFillRect(renderer, &box);
  SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
  for (int i = 0; i < count; ++i) {
    DrawText(renderer, x + pad, y + pad + i * line_height * scale, scale, lines[i]);
  }
}

void Render(App& app, uint64_t now) {
  const Theme& theme = kThemes[app.settings.theme];
  if (wqx::CopyLcdBuffer(app.lcd) || app.redraw) {
    uint32_t* out = app.pixels;
    for (uint8_t byte : app.lcd) {
      for (int bit = 7; bit >= 0; --bit) {
        *out++ = (byte >> bit) & 1 ? theme.on : theme.off;
      }
    }
    SDL_UpdateTexture(app.texture, nullptr, app.pixels, kScreenWidth * sizeof(uint32_t));
    app.redraw = false;
  }

  int width = 0, height = 0;
  SDL_GetCurrentRenderOutputSize(app.renderer, &width, &height);
  // Largest integer scale that fits, centered: keeps every LCD pixel square.
  int scale = std::max(1, std::min(width / kScreenWidth, height / kScreenHeight));
  SDL_FRect screen = {static_cast<float>((width - kScreenWidth * scale) / 2),
                      static_cast<float>((height - kScreenHeight * scale) / 2),
                      static_cast<float>(kScreenWidth * scale),
                      static_cast<float>(kScreenHeight * scale)};
  SetDrawColor(app.renderer, theme.background);
  SDL_RenderClear(app.renderer);
  SDL_RenderTexture(app.renderer, app.texture, nullptr, &screen);

  SDL_SetRenderDrawBlendMode(app.renderer, SDL_BLENDMODE_BLEND);
  if (app.settings.grid && scale >= 3) {
    // Thin gaps between LCD pixels, like the real panel.
    float line = std::max(1, scale / 6);
    SDL_FRect lines[kScreenWidth + kScreenHeight];
    int n = 0;
    for (int x = 1; x < kScreenWidth; ++x) {
      lines[n++] = {screen.x + x * scale, screen.y, line, screen.h};
    }
    for (int y = 1; y < kScreenHeight; ++y) {
      lines[n++] = {screen.x, screen.y + y * scale, screen.w, line};
    }
    SetDrawColor(app.renderer, theme.background, 70);
    SDL_RenderFillRects(app.renderer, lines, n);
  }

  // Overlays, sized relative to the window.
  constexpr int kChar = SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE;
  int text_scale = std::max(
      1, std::min(width / (kHelpColumns * kChar), height / (kHelpRows * (kChar + 2))));
  float margin = 4 * text_scale;
  if (app.fast_forward || app.trigger_fast_forward) {
    const char* ff = ">>";
    DrawTextBox(app.renderer, width - margin - 3 * kChar * text_scale, margin, text_scale, &ff, 1);
  }
  if (app.show_help) {
    constexpr int count = sizeof(kHelpLines) / sizeof(kHelpLines[0]);
    DrawTextBox(app.renderer, margin, margin, text_scale, kHelpLines, count);
  } else if (now < app.toast_until_ns) {
    const char* text = app.toast.c_str();
    float y = height - margin - 2 * kChar * text_scale;
    DrawTextBox(app.renderer, margin, y, text_scale, &text, 1);
  }
  SDL_SetRenderDrawBlendMode(app.renderer, SDL_BLENDMODE_NONE);
}

// Default window scale: as large as fits in part of the display.
int DefaultScale() {
  SDL_Rect bounds;
  if (!SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &bounds)) return 4;
  int scale = std::min(static_cast<int>(bounds.w * kDefaultWindowShare) / kScreenWidth,
                       static_cast<int>(bounds.h * kDefaultWindowShare) / kScreenHeight);
  return std::max(2, scale);
}

// ---- Input

void RunCommand(App& app, Command command) {
  switch (command) {
    case Command::kSaveSlot: {
      std::string name = std::to_string(app.settings.slot);
      if (SaveToSlot(app, name)) {
        Toast(app, "Saved to slot " + name);
      } else {
        Toast(app, "SAVE TO SLOT " + name + " FAILED", kToastNs * 3);
      }
      break;
    }
    case Command::kLoadSlot: {
      std::string name = std::to_string(app.settings.slot);
      if (!SlotExists(app, name)) {
        Toast(app, "Slot " + name + " is empty");
      } else if (BackUpForUndo(app)) {
        if (LoadFromSlot(app, name)) {
          Toast(app, "Loaded slot " + name + " (Ctrl+Z undoes)", kToastNs * 2);
        } else {
          Toast(app, "Slot " + name + " is damaged", kToastNs * 2);
        }
      }
      break;
    }
    case Command::kUndo: {
      // Swaps the running machine with the undo backup, so a second undo
      // redoes.
      if (!SlotExists(app, "undo")) {
        Toast(app, "Nothing to undo");
        break;
      }
      std::string redo = "redo";
      if (!SaveToSlot(app, redo) || !LoadFromSlot(app, "undo")) {
        Toast(app, "Undo failed", kToastNs * 2);
        break;
      }
      SDL_RenamePath(SlotStates(app, redo).c_str(), SlotStates(app, "undo").c_str());
      SDL_RenamePath(SlotFlash(app, redo).c_str(), SlotFlash(app, "undo").c_str());
      Toast(app, "Undone (Ctrl+Z again redoes)");
      break;
    }
    case Command::kRestart:
      if (BackUpForUndo(app)) {
        ReleaseAllKeys(app);
        BootIntoGame(app);
        Toast(app, "Restarted (Ctrl+Z undoes)", kToastNs * 2);
      }
      break;
    case Command::kTheme:
      app.settings.theme = (app.settings.theme + 1) % kThemeCount;
      app.redraw = true;
      SaveSettings(app);
      Toast(app, std::string("Theme: ") + kThemes[app.settings.theme].name);
      break;
    case Command::kGrid:
      app.settings.grid = !app.settings.grid;
      SaveSettings(app);
      Toast(app, app.settings.grid ? "Pixel grid on" : "Pixel grid off");
      break;
    case Command::kSound:
      app.settings.sound = !app.settings.sound;
      SaveSettings(app);
      if (!app.audio) {
        Toast(app, "No audio device");
      } else {
        Toast(app, app.settings.sound ? "Sound on" : "Sound off");
      }
      break;
    case Command::kFullscreen:
      ToggleFullscreen(app);
      break;
    case Command::kPower:
      // Held like the real key; released with the P key.
      wqx::SetKey(kKeyPower, true);
      app.power_held = true;
      break;
    case Command::kQuit:
    case Command::kNone:
      break;
  }
}

void OpenHelp(App& app) {
  ReleaseAllKeys(app);
  app.show_help = true;
}

// Left stick as arrows, with hysteresis.
void UpdateStick(App& app, int value, int& state, uint8_t negative, uint8_t positive) {
  int next = state;
  if (value <= -kStickPress) next = -1;
  else if (value >= kStickPress) next = 1;
  else if (value > -kStickRelease && value < kStickRelease) next = 0;
  if (next == state) return;
  if (state) wqx::SetKey(state < 0 ? negative : positive, false);
  if (next) wqx::SetKey(next < 0 ? negative : positive, true);
  state = next;
}

SDL_AppResult HandleKey(App& app, const SDL_KeyboardEvent& key_event) {
  bool down = key_event.down;
  SDL_Keycode key = key_event.key;
  if (key == kFastForwardKey) {
    app.fast_forward = down && !app.show_help;
    return SDL_APP_CONTINUE;
  }
  if (key_event.repeat) return SDL_APP_CONTINUE;
  if (app.show_help) {
    // The help pauses the game; the next key press closes it.
    if (down) app.show_help = false;
    return SDL_APP_CONTINUE;
  }
  if (!down) {
    // Always deliver releases, whatever the modifiers are now.
    for (const KeyBinding& binding : kKeyBindings) {
      if (binding.sdl == key) wqx::SetKey(binding.nc1020, false);
    }
    if (key == SDLK_P && app.power_held) {
      wqx::SetKey(kKeyPower, false);
      app.power_held = false;
    }
    return SDL_APP_CONTINUE;
  }

  SDL_Keymod mod = key_event.mod;
  if (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) {
    for (const CommandBinding& binding : kCommandBindings) {
      if (binding.sdl != key) continue;
      if (binding.command == Command::kQuit) return SDL_APP_SUCCESS;
      RunCommand(app, binding.command);
    }
    return SDL_APP_CONTINUE;
  }
  if ((mod & SDL_KMOD_ALT) && (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
    ToggleFullscreen(app);
    return SDL_APP_CONTINUE;
  }
  if (key == kHelpKey) {
    OpenHelp(app);
  } else if (key == kFullscreenKey) {
    ToggleFullscreen(app);
  } else if (key >= SDLK_1 && key <= SDLK_9) {
    app.settings.slot = static_cast<int>(key - SDLK_1) + 1;
    SaveSettings(app);
    Toast(app, DescribeSlot(app, app.settings.slot));
  }
  for (const KeyBinding& binding : kKeyBindings) {
    if (binding.sdl == key) wqx::SetKey(binding.nc1020, true);
  }
  return SDL_APP_CONTINUE;
}

}  // namespace

SDL_AppResult SDL_AppInit(void** appstate, int argc, char* argv[]) {
  int scale = 0;  // 0 = fit the display
  std::string data_dir = ".";
  uint64_t screenshot_ms = 0;
  std::string screenshot_path;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--scale" && i + 1 < argc) {
      scale = std::atoi(argv[++i]);
    } else if (arg == "--data" && i + 1 < argc) {
      data_dir = argv[++i];
    } else if (arg == "--screenshot" && i + 2 < argc) {
      screenshot_ms = std::strtoull(argv[++i], nullptr, 10);
      screenshot_path = argv[++i];
    } else {
      SDL_Log("usage: %s [--scale N] [--data DIR] [--screenshot MS FILE]", argv[0]);
      return SDL_APP_FAILURE;
    }
  }

  App* app = new App;
  *appstate = app;

  std::string rom_path = data_dir + "/obj_lu.bin";
  std::string nor_path = data_dir + "/nc1020.fls";
  app->states_path = data_dir + "/nc1020.sts";
  app->slots_dir = data_dir + "/slots/";
  if (!FileExists(rom_path)) return Fail("Missing ROM file: " + rom_path);
  if (!FileExists(nor_path)) return Fail("Missing flash file: " + nor_path);

  SDL_SetAppMetadata("NC1020", nullptr, "com.github.nc1020");
  // Pace SDL_AppIterate even where vsync is unavailable.
  SDL_SetHint(SDL_HINT_MAIN_CALLBACK_RATE, "60");
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    return Fail(std::string("SDL_Init failed: ") + SDL_GetError());
  }
  bool screenshot_mode = !screenshot_path.empty();
  if (!screenshot_mode) {
    if (char* pref = SDL_GetPrefPath("nc1020", "NC1020")) {
      app->settings_path = std::string(pref) + "settings.ini";
      SDL_free(pref);
      LoadSettings(*app);
    }
  }
  if (scale < 1) scale = DefaultScale();
  SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (app->settings.fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
  if (!SDL_CreateWindowAndRenderer("黄金英雄坛说 - NC1020", kScreenWidth * scale,
                                   kScreenHeight * scale, flags, &app->window,
                                   &app->renderer)) {
    return Fail(std::string("Cannot create window: ") + SDL_GetError());
  }
  SDL_SetWindowMinimumSize(app->window, kScreenWidth, kScreenHeight);
  SDL_SetRenderVSync(app->renderer, 1);
  app->texture = SDL_CreateTexture(app->renderer, SDL_PIXELFORMAT_XRGB8888,
                                   SDL_TEXTUREACCESS_STREAMING, kScreenWidth, kScreenHeight);
  if (!app->texture) {
    return Fail(std::string("Cannot create texture: ") + SDL_GetError());
  }
  SDL_SetTextureScaleMode(app->texture, SDL_SCALEMODE_NEAREST);

  // Sound is optional: carry on silently without an audio device.
  if (!screenshot_mode && SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    SDL_AudioSpec spec = {SDL_AUDIO_F32, 1, kSampleRate};
    app->audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec,
                                           nullptr, nullptr);
    if (app->audio) SDL_ResumeAudioStreamDevice(app->audio);
  }
  if (!app->audio && !screenshot_mode) {
    SDL_Log("No sound: %s", SDL_GetError());
  }

  wqx::Initialize({
      .romPath = rom_path,
      .norFlashPath = nor_path,
      .statesPath = app->states_path,
  });
  // Loads flash, then the saved state if there is one (else cold boots).
  wqx::LoadNC1020();
  app->emulator_ready = true;
  if (FileExists(app->states_path)) {
    SDL_Log("Resumed from %s", app->states_path.c_str());
  } else {
    BootIntoGame(*app);
  }
  app->seen_nor_writes = wqx::NorWriteCount();

  Toast(*app, "Press ? for help", kStartupToastNs);
  app->last_ns = SDL_GetTicksNS();
  if (screenshot_mode) {
    app->screenshot_path = screenshot_path;
    app->screenshot_at_ns = app->last_ns + screenshot_ms * 1000000 + 1;
  }
  return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void* appstate, SDL_Event* event) {
  App& app = *static_cast<App*>(appstate);
  switch (event->type) {
    case SDL_EVENT_QUIT:
      return SDL_APP_SUCCESS;

    case SDL_EVENT_WINDOW_FOCUS_LOST:
      ReleaseAllKeys(app);
      break;

    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
      app.settings.fullscreen = event->type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN;
      if (app.settings.fullscreen) {
        SDL_HideCursor();
      } else {
        SDL_ShowCursor();
      }
      SaveSettings(app);
      break;

    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
      return HandleKey(app, event->key);

    case SDL_EVENT_GAMEPAD_ADDED:
      SDL_OpenGamepad(event->gdevice.which);
      break;

    case SDL_EVENT_GAMEPAD_REMOVED:
      ReleaseAllKeys(app);
      break;

    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
      bool down = event->gbutton.down;
      if (app.show_help) {
        if (down) app.show_help = false;
        break;
      }
      if (event->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
        if (down) OpenHelp(app);
        break;
      }
      for (const ButtonBinding& binding : kButtonBindings) {
        if (binding.button == event->gbutton.button) wqx::SetKey(binding.nc1020, down);
      }
      break;
    }

    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      if (app.show_help) break;
      switch (event->gaxis.axis) {
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
          app.trigger_fast_forward = event->gaxis.value > SDL_JOYSTICK_AXIS_MAX / 2;
          break;
        case SDL_GAMEPAD_AXIS_LEFTX:
          UpdateStick(app, event->gaxis.value, app.stick_x, kKeyLeft, kKeyRight);
          break;
        case SDL_GAMEPAD_AXIS_LEFTY:
          UpdateStick(app, event->gaxis.value, app.stick_y, kKeyUp, kKeyDown);
          break;
        default:
          break;
      }
      break;

    default:
      break;
  }
  return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void* appstate) {
  App& app = *static_cast<App*>(appstate);
  uint64_t now = SDL_GetTicksNS();
  uint64_t elapsed = now - app.last_ns;
  app.last_ns = now;

  if (app.show_help) {
    app.pending_ns = 0;  // paused
  } else if (app.fast_forward || app.trigger_fast_forward) {
    // Emulate as much as fits in the frame budget.
    app.pending_ns = 0;
    uint64_t start = SDL_GetTicksNS();
    while (SDL_GetTicksNS() - start < kFastForwardBudgetNs) {
      EmulateSilently(app, 10);
    }
  } else {
    app.pending_ns += elapsed;
    if (app.pending_ns > kMaxCatchUpNs) app.pending_ns = kMaxCatchUpNs;
    uint32_t ms = static_cast<uint32_t>(app.pending_ns / 1000000);
    if (ms > 0) {
      Emulate(app, ms);
      app.pending_ns -= static_cast<uint64_t>(ms) * 1000000;
    }
  }
  FlushAudio(app);

  if (!app.screenshot_at_ns) AutosaveIfFlashChanged(app, now);
  Render(app, now);
  if (app.screenshot_at_ns && now >= app.screenshot_at_ns) {
    // Read back the frame before presenting it.
    SDL_Surface* shot = SDL_RenderReadPixels(app.renderer, nullptr);
    bool ok = shot && SDL_SaveBMP(shot, app.screenshot_path.c_str());
    SDL_DestroySurface(shot);
    if (!ok) return Fail(std::string("Screenshot failed: ") + SDL_GetError());
    SDL_Log("Wrote %s", app.screenshot_path.c_str());
    app.emulator_ready = false;  // exit without saving
    return SDL_APP_SUCCESS;
  }
  SDL_RenderPresent(app.renderer);
  return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void* appstate, SDL_AppResult result) {
  App* app = static_cast<App*>(appstate);
  if (!app) return;
  if (app->emulator_ready && result == SDL_APP_SUCCESS) SaveAll(*app, nullptr);
  SDL_DestroyAudioStream(app->audio);
  // SDL destroys the window and renderer itself after this returns.
  delete app;
}
