// Headless driver for the NC1020 core.
//
// Runs the emulator without any UI, driven by a small script, so that
// behaviour can be compared between builds and screenshots can be taken.
//
// Usage: headless <rom> <nor.fls> <states.sts|-> <script>
//
// Script commands (one per line, '#' starts a comment):
//   run <ms>             advance emulated time
//   key <id> <ms>        hold key <id> (hex) for <ms>, then release and run <ms>
//   dump <file.pbm>      write the LCD as a PBM image
//   hash                 print an FNV-1a hash of the LCD
//   save <file.sts>      write the emulator state
//   commit               write flash and state back to the files given on
//                        the command line (use copies!)
//
// The NOR flash file is only written by "commit".

#include "../nc1020.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

static const int kWidth = 160;
static const int kHeight = 80;
static const int kSliceMs = 1000 / 30;

static uint8_t lcd[kWidth * kHeight / 8];

static void Run(uint32_t ms) {
  while (ms > 0) {
    uint32_t slice = ms < kSliceMs ? ms : kSliceMs;
    wqx::RunTimeSlice(slice, false);
    ms -= slice;
  }
}

static uint32_t Hash() {
  wqx::CopyLcdBuffer(lcd);
  uint32_t h = 2166136261u;
  for (uint8_t b : lcd) h = (h ^ b) * 16777619u;
  return h;
}

static bool Dump(const std::string& path) {
  wqx::CopyLcdBuffer(lcd);
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return false;
  fprintf(f, "P4\n%d %d\n", kWidth, kHeight);
  fwrite(lcd, 1, sizeof(lcd), f);
  fclose(f);
  return true;
}

int main(int argc, char** argv) {
  if (argc != 5) {
    fprintf(stderr, "usage: %s <rom> <nor.fls> <states.sts|-> <script>\n", argv[0]);
    return 2;
  }
  std::string states = argv[3];
  wqx::WqxRom rom = {
      .romPath = argv[1],
      .norFlashPath = argv[2],
      // A path that does not exist makes LoadNC1020 cold-boot.
      .statesPath = states == "-" ? "/nonexistent/nc1020.sts" : states,
  };
  wqx::Initialize(rom);
  wqx::LoadNC1020();

  std::ifstream script(argv[4]);
  if (!script) {
    fprintf(stderr, "cannot open script %s\n", argv[4]);
    return 2;
  }
  std::string line;
  int lineno = 0;
  while (std::getline(script, line)) {
    ++lineno;
    line = line.substr(0, line.find('#'));
    std::istringstream in(line);
    std::string cmd;
    if (!(in >> cmd)) continue;
    if (cmd == "run") {
      uint32_t ms;
      in >> ms;
      Run(ms);
    } else if (cmd == "key") {
      std::string id;
      uint32_t ms;
      in >> id >> ms;
      uint8_t key = (uint8_t)strtoul(id.c_str(), nullptr, 16);
      wqx::SetKey(key, true);
      Run(ms);
      wqx::SetKey(key, false);
      Run(ms);
    } else if (cmd == "dump") {
      std::string path;
      in >> path;
      if (!Dump(path)) {
        fprintf(stderr, "line %d: cannot write %s\n", lineno, path.c_str());
        return 1;
      }
    } else if (cmd == "hash") {
      printf("%08x\n", Hash());
    } else if (cmd == "save") {
      std::string path;
      in >> path;
      if (!wqx::SaveStatesTo(path)) {
        fprintf(stderr, "line %d: cannot write %s\n", lineno, path.c_str());
        return 1;
      }
    } else if (cmd == "commit") {
      wqx::SaveNC1020();
    } else {
      fprintf(stderr, "line %d: unknown command %s\n", lineno, cmd.c_str());
      return 1;
    }
  }
#ifdef NC1020_PROFILE
  wqx::PrintProfile();
#endif
  return 0;
}
