// SDL3 frontend for the NC1020 emulator.
//
// Usage: nc1020 [--scale N] [--data DIR] [--screenshot MS FILE]
//
// --scale sets the initial window size (default: fits the display).
// --screenshot runs for MS milliseconds, writes the rendered window to FILE
// (BMP) and exits without saving; it is meant for automated checks, e.g.
// with SDL_VIDEO_DRIVER=dummy. It ignores the saved settings.
//
// Display settings (theme, pixel grid, fullscreen) are kept in
// settings.ini in SDL's per-user preference directory.
//
// DIR (default: current directory) must contain obj_lu.bin and nc1020.fls.
// The emulator state is kept in DIR/nc1020.sts. If there is no state file,
// the machine boots straight into 黄金英雄坛说.

#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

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

// LCD color themes (XRGB8888), cycled with F3.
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

// NC1020 key codes used below.
enum : uint8_t {
  kKeyF1 = 0x10,        // 飞行
  kKeyF4 = 0x13,        // in-game menu
  kKeyHome = 0x08,      // F10, main screen
  kKeyApps = 0x0E,      // F11, 应用程序
  kKeyPower = 0x0F,
  kKeyEnter = 0x1D,
  kKeyEsc = 0x3B,
  kKeyUp = 0x1A,
  kKeyDown = 0x1B,
  kKeyLeft = 0x3F,
  kKeyRight = 0x1F,
  kKeyPageUp = 0x37,
  kKeyPageDown = 0x1E,
  kKeyX = 0x31,
  kKeyY = 0x25,
};

struct KeyBinding {
  SDL_Keycode sdl;
  uint8_t nc1020;
};

// Keyboard bindings. The letter keys match the GameShell's button layout.
constexpr KeyBinding kKeyBindings[] = {
    {SDLK_RIGHT, kKeyRight},
    {SDLK_LEFT, kKeyLeft},
    {SDLK_DOWN, kKeyDown},
    {SDLK_UP, kKeyUp},
    {SDLK_U, kKeyF1},          // GameShell X
    {SDLK_I, kKeyF4},          // GameShell Y
    {SDLK_J, kKeyEnter},       // GameShell A
    {SDLK_RETURN, kKeyEnter},
    {SDLK_K, kKeyEsc},         // GameShell B
    {SDLK_ESCAPE, kKeyEsc},    // GameShell MENU
    {SDLK_KP_ENTER, kKeyHome}, // GameShell START
    {SDLK_SPACE, kKeyApps},    // GameShell SELECT
    {SDLK_Y, kKeyX},           // GameShell Shift-X
    {SDLK_0, kKeyY},           // GameShell Shift-Y
    {SDLK_H, kKeyPageUp},      // GameShell Shift-A
    {SDLK_L, kKeyPageDown},    // GameShell Shift-B
    {SDLK_F12, kKeyPower},     // out of the way: it switches the machine off
};

struct ButtonBinding {
  SDL_GamepadButton button;
  uint8_t nc1020;
};

// Gamepad bindings, by button position (SOUTH is A on Xbox, B on Nintendo).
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

// Frontend-only keys.
constexpr SDL_Keycode kHelpKey = SDLK_F1;
constexpr SDL_Keycode kSaveStateKey = SDLK_F2;
constexpr SDL_Keycode kThemeKey = SDLK_F3;
constexpr SDL_Keycode kLoadStateKey = SDLK_F4;
constexpr SDL_Keycode kBootGameKey = SDLK_F5;
constexpr SDL_Keycode kGridKey = SDLK_F6;
constexpr SDL_Keycode kFullscreenKey = SDLK_F11;  // or Alt+Enter
constexpr SDL_Keycode kFastForwardKey = SDLK_TAB;
constexpr SDL_Keycode kQuitKey = SDLK_BACKSPACE;  // GameShell Shift-MENU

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

constexpr const char* kHelpLines[] = {
    "KEYS            (any key closes this)",
    "Arrows       move",
    "J / Enter    confirm",
    "K / Esc      back",
    "U  F1 (fly)  I  F4 (menu)",
    "H / L        page up / down",
    "Space apps   Keypad-Enter home",
    "F2 / F4      save / load state",
    "F5           restart into the game",
    "F3 theme     F6 pixel grid",
    "F11          fullscreen",
    "Tab (hold)   fast-forward",
    "F12 power    Backspace save+quit",
};
// Text area the help needs, in 8x8 characters (with a margin).
constexpr int kHelpColumns = 40;
constexpr int kHelpRows = 16;

struct Settings {
  int theme = 0;
  bool grid = true;
  bool fullscreen = false;
};

struct App {
  SDL_Window* window = nullptr;
  SDL_Renderer* renderer = nullptr;
  SDL_Texture* texture = nullptr;
  std::string states_path;
  std::string backup_path;
  std::string settings_path;  // empty = don't persist settings
  Settings settings;
  bool emulator_ready = false;
  bool show_help = false;
  bool redraw = true;  // re-convert the LCD even if it did not change
  std::string toast;
  uint64_t toast_until_ns = 0;
  bool fast_forward = false;
  bool trigger_fast_forward = false;
  uint64_t last_ns = 0;
  uint64_t pending_ns = 0;
  uint64_t screenshot_at_ns = 0;  // 0 = no screenshot requested
  // Autosave: the game's own 存档 only changes the emulated flash in memory,
  // so write flash+state to disk once the game has stopped writing flash.
  uint32_t seen_nor_writes = 0;
  bool nor_dirty = false;
  uint64_t nor_changed_ns = 0;
  std::string screenshot_path;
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
    } else if (key == "fullscreen") {
      app.settings.fullscreen = value == "1";
    }
  }
}

void SaveSettings(const App& app) {
  if (app.settings_path.empty()) return;
  std::string text = std::string("theme=") + kThemes[app.settings.theme].name + "\n" +
                     "grid=" + (app.settings.grid ? "1" : "0") + "\n" +
                     "fullscreen=" + (app.settings.fullscreen ? "1" : "0") + "\n";
  if (!SDL_SaveFile(app.settings_path.c_str(), text.data(), text.size())) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Cannot write %s: %s",
                 app.settings_path.c_str(), SDL_GetError());
  }
}

// Shows a short message on screen (ASCII only: SDL's debug font).
void Toast(App& app, const std::string& text, uint64_t duration_ns = kToastNs) {
  app.toast = text;
  app.toast_until_ns = SDL_GetTicksNS() + duration_ns;
}

// Releases every NC1020 key, e.g. when the window loses focus and the
// key-up events would go elsewhere.
void ReleaseAllKeys(App& app) {
  for (const KeyBinding& binding : kKeyBindings) wqx::SetKey(binding.nc1020, false);
  for (const ButtonBinding& binding : kButtonBindings) wqx::SetKey(binding.nc1020, false);
  app.fast_forward = false;
  app.trigger_fast_forward = false;
}

void ToggleFullscreen(App& app) {
  bool fullscreen = !(SDL_GetWindowFlags(app.window) & SDL_WINDOW_FULLSCREEN);
  SDL_SetWindowFullscreen(app.window, fullscreen);
}

void RunEmulator(uint32_t ms) {
  wqx::RunTimeSlice(ms, false);
}

void BootIntoGame() {
  wqx::ColdBoot();
  for (const MacroStep& step : kBootGameMacro) {
    if (step.key) {
      wqx::SetKey(step.key, true);
      RunEmulator(kMacroHoldMs);
      wqx::SetKey(step.key, false);
    }
    RunEmulator(step.wait_ms);
  }
}

// Flash and state are always written as a pair: the OS caches filesystem
// pointers in RAM, so a state file restored with a different flash file
// makes the game's own 存档 fail.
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
  int text_scale = std::max(1, std::min(width / (kHelpColumns * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE),
                                        height / (kHelpRows * (SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE + 2))));
  float margin = 4 * text_scale;
  if (app.fast_forward || app.trigger_fast_forward) {
    const char* ff = ">>";
    DrawTextBox(app.renderer, width - margin - (2 + 1) * 8 * text_scale, margin, text_scale, &ff, 1);
  }
  if (app.show_help) {
    constexpr int count = sizeof(kHelpLines) / sizeof(kHelpLines[0]);
    DrawTextBox(app.renderer, margin, margin, text_scale, kHelpLines, count);
  } else if (now < app.toast_until_ns) {
    const char* text = app.toast.c_str();
    float y = height - margin - (8 + 8) * text_scale;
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
  app->backup_path = data_dir + "/nc1020.sts.bak";
  if (!FileExists(rom_path)) return Fail("Missing ROM file: " + rom_path);
  if (!FileExists(nor_path)) return Fail("Missing flash file: " + nor_path);

  SDL_SetAppMetadata("NC1020", nullptr, "com.github.nc1020");
  // Pace SDL_AppIterate even where vsync is unavailable.
  SDL_SetHint(SDL_HINT_MAIN_CALLBACK_RATE, "60");
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    return Fail(std::string("SDL_Init failed: ") + SDL_GetError());
  }
  if (screenshot_path.empty()) {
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
    BootIntoGame();
  }

  Toast(*app, "F1: help", kStartupToastNs);
  app->last_ns = SDL_GetTicksNS();
  if (!screenshot_path.empty()) {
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
    case SDL_EVENT_KEY_UP: {
      bool down = event->type == SDL_EVENT_KEY_DOWN;
      SDL_Keycode key = event->key.key;
      if (key == kFastForwardKey) {
        app.fast_forward = down && !app.show_help;
        break;
      }
      if (event->key.repeat) break;
      if (app.show_help) {
        // The help pauses the game; the next key press closes it.
        if (down) app.show_help = false;
        break;
      }
      if (key == SDLK_RETURN && (event->key.mod & SDL_KMOD_ALT)) {
        if (down) ToggleFullscreen(app);
        break;
      }
      for (const KeyBinding& binding : kKeyBindings) {
        if (binding.sdl == key) wqx::SetKey(binding.nc1020, down);
      }
      if (!down) break;
      if (key == kQuitKey) {
        return SDL_APP_SUCCESS;
      } else if (key == kHelpKey) {
        ReleaseAllKeys(app);
        app.show_help = true;
      } else if (key == kSaveStateKey) {
        SaveAll(app, "State saved");
      } else if (key == kLoadStateKey) {
        if (FileExists(app.states_path)) {
          // Restores flash and RAM together, as saved by F2.
          wqx::LoadNC1020();
          app.seen_nor_writes = wqx::NorWriteCount();
          app.nor_dirty = false;
          SDL_Log("Loaded state from %s", app.states_path.c_str());
          Toast(app, "State loaded");
        } else {
          SDL_Log("No saved state at %s", app.states_path.c_str());
          Toast(app, "No saved state");
        }
      } else if (key == kBootGameKey) {
        // Keep the previous session recoverable: F5 discards unsaved RAM.
        if (wqx::SaveStatesTo(app.backup_path)) {
          SDL_Log("Previous state backed up to %s", app.backup_path.c_str());
        }
        BootIntoGame();
        Toast(app, "Restarted (old state: nc1020.sts.bak)", kToastNs * 2);
      } else if (key == kThemeKey) {
        app.settings.theme = (app.settings.theme + 1) % kThemeCount;
        app.redraw = true;
        SaveSettings(app);
        Toast(app, std::string("Theme: ") + kThemes[app.settings.theme].name);
      } else if (key == kGridKey) {
        app.settings.grid = !app.settings.grid;
        SaveSettings(app);
        Toast(app, app.settings.grid ? "Pixel grid on" : "Pixel grid off");
      } else if (key == kFullscreenKey) {
        ToggleFullscreen(app);
      }
      break;
    }

    case SDL_EVENT_GAMEPAD_ADDED:
      SDL_OpenGamepad(event->gdevice.which);
      break;

    case SDL_EVENT_GAMEPAD_REMOVED:
      ReleaseAllKeys(app);
      break;

    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
      bool down = event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
      if (app.show_help) {
        if (down) app.show_help = false;
        break;
      }
      if (event->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
        if (down) {
          ReleaseAllKeys(app);
          app.show_help = true;
        }
        break;
      }
      for (const ButtonBinding& binding : kButtonBindings) {
        if (binding.button == event->gbutton.button) wqx::SetKey(binding.nc1020, down);
      }
      break;
    }

    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      // Right trigger fast-forwards.
      if (event->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
        app.trigger_fast_forward = event->gaxis.value > SDL_JOYSTICK_AXIS_MAX / 2;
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
      RunEmulator(10);
    }
  } else {
    app.pending_ns += elapsed;
    if (app.pending_ns > kMaxCatchUpNs) app.pending_ns = kMaxCatchUpNs;
    uint32_t ms = static_cast<uint32_t>(app.pending_ns / 1000000);
    if (ms > 0) {
      RunEmulator(ms);
      app.pending_ns -= static_cast<uint64_t>(ms) * 1000000;
    }
  }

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
  if (app->emulator_ready && result == SDL_APP_SUCCESS) SaveAll(*app);
  // SDL destroys the window and renderer itself after this returns.
  delete app;
}
