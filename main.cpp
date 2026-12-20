// SDL3 frontend for the NC1020 emulator.
//
// Usage: nc1020 [--scale N] [--data DIR] [--screenshot MS FILE]
//
// --screenshot runs for MS milliseconds, writes the rendered window to FILE
// (BMP) and exits without saving; it is meant for automated checks, e.g.
// with SDL_VIDEO_DRIVER=offscreen.
//
// DIR (default: current directory) must contain obj_lu.bin and nc1020.fls.
// The emulator state is kept in DIR/nc1020.sts. If there is no state file,
// the machine boots straight into 黄金英雄坛说.

#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <cstdlib>
#include <string>

#include "nc1020.h"

namespace {

constexpr int kScreenWidth = 160;
constexpr int kScreenHeight = 80;
constexpr int kDefaultScale = 2;
// Longest stretch of emulated time run in one go; avoids a huge catch-up
// after the process was suspended.
constexpr uint64_t kMaxCatchUpNs = 100 * 1000000ull;
// Real time budget per frame spent emulating while fast-forwarding.
constexpr uint64_t kFastForwardBudgetNs = 12 * 1000000ull;
// Wall time without flash writes before an autosave.
constexpr uint64_t kAutosaveDelayNs = 1000 * 1000000ull;

constexpr uint32_t kOnColor = 0xFF000000;   // black (XRGB8888)
constexpr uint32_t kOffColor = 0xFFFFFFFF;  // white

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
    {SDLK_KP_ENTER, kKeyHome}, // GameShell START
    {SDLK_SPACE, kKeyApps},    // GameShell SELECT
    {SDLK_Y, kKeyX},           // GameShell Shift-X
    {SDLK_0, kKeyY},           // GameShell Shift-Y
    {SDLK_H, kKeyPageUp},      // GameShell Shift-A
    {SDLK_L, kKeyPageDown},    // GameShell Shift-B
    {SDLK_ESCAPE, kKeyPower},  // GameShell MENU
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
constexpr SDL_Keycode kSaveStateKey = SDLK_F2;
constexpr SDL_Keycode kLoadStateKey = SDLK_F4;
constexpr SDL_Keycode kBootGameKey = SDLK_F5;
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

struct App {
  SDL_Window* window = nullptr;
  SDL_Renderer* renderer = nullptr;
  SDL_Texture* texture = nullptr;
  std::string states_path;
  std::string backup_path;
  bool emulator_ready = false;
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
void SaveAll(App& app) {
  if (wqx::SaveNC1020()) {
    SDL_Log("Saved flash and state to %s", app.states_path.c_str());
  } else {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Saving flash/state failed");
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
    SaveAll(app);
  }
}

void Render(App& app) {
  if (wqx::CopyLcdBuffer(app.lcd)) {
    uint32_t* out = app.pixels;
    for (uint8_t byte : app.lcd) {
      for (int bit = 7; bit >= 0; --bit) {
        *out++ = (byte >> bit) & 1 ? kOnColor : kOffColor;
      }
    }
    SDL_UpdateTexture(app.texture, nullptr, app.pixels, kScreenWidth * sizeof(uint32_t));
  }
  SDL_SetRenderDrawColor(app.renderer, 0, 0, 0, 255);
  SDL_RenderClear(app.renderer);
  SDL_RenderTexture(app.renderer, app.texture, nullptr, nullptr);
}

void PrintHelp() {
  SDL_Log(
      "Keys: arrows move, J/Enter confirm, K back, U 飞行, I menu,\n"
      "      Space 应用程序, Esc power, Tab (hold) fast-forward,\n"
      "      F2 save state, F4 load state, F5 restart into the game,\n"
      "      Backspace save and quit.");
}

}  // namespace

SDL_AppResult SDL_AppInit(void** appstate, int argc, char* argv[]) {
  int scale = kDefaultScale;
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
  if (scale < 1) scale = 1;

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
  if (!SDL_CreateWindowAndRenderer("黄金英雄坛说 - NC1020", kScreenWidth * scale,
                                   kScreenHeight * scale, SDL_WINDOW_RESIZABLE,
                                   &app->window, &app->renderer)) {
    return Fail(std::string("Cannot create window: ") + SDL_GetError());
  }
  SDL_SetRenderVSync(app->renderer, 1);
  SDL_SetRenderLogicalPresentation(app->renderer, kScreenWidth, kScreenHeight,
                                   SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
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

  PrintHelp();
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

    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
      bool down = event->type == SDL_EVENT_KEY_DOWN;
      SDL_Keycode key = event->key.key;
      if (key == kFastForwardKey) {
        app.fast_forward = down;
        break;
      }
      if (event->key.repeat) break;
      for (const KeyBinding& binding : kKeyBindings) {
        if (binding.sdl == key) wqx::SetKey(binding.nc1020, down);
      }
      if (!down) break;
      if (key == kQuitKey) {
        return SDL_APP_SUCCESS;
      } else if (key == kSaveStateKey) {
        SaveAll(app);
      } else if (key == kLoadStateKey) {
        if (FileExists(app.states_path)) {
          // Restores flash and RAM together, as saved by F2.
          wqx::LoadNC1020();
          app.seen_nor_writes = wqx::NorWriteCount();
          app.nor_dirty = false;
          SDL_Log("Loaded state from %s", app.states_path.c_str());
        } else {
          SDL_Log("No saved state at %s", app.states_path.c_str());
        }
      } else if (key == kBootGameKey) {
        // Keep the previous session recoverable: F5 discards unsaved RAM.
        if (wqx::SaveStatesTo(app.backup_path)) {
          SDL_Log("Previous state backed up to %s", app.backup_path.c_str());
        }
        BootIntoGame();
      }
      break;
    }

    case SDL_EVENT_GAMEPAD_ADDED:
      SDL_OpenGamepad(event->gdevice.which);
      break;

    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
      bool down = event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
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

  if (app.fast_forward || app.trigger_fast_forward) {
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
  Render(app);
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
