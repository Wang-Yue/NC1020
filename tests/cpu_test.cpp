// Runs a Klaus Dormann style 6502 test image against the NC1020 CPU core.
//
// Usage: cpu_test <image.bin> <load_addr> <start_pc> <success_pc>
// (addresses in hex). The test ends when the program traps (jumps or
// branches to itself); it passes if the trap address is <success_pc>.

#include "../nc1020.h"

#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
  if (argc != 5) {
    fprintf(stderr, "usage: %s <image.bin> <load_addr> <start_pc> <success_pc>\n", argv[0]);
    return 2;
  }
  unsigned load = strtoul(argv[2], nullptr, 16);
  uint16_t start = (uint16_t)strtoul(argv[3], nullptr, 16);
  uint16_t success = (uint16_t)strtoul(argv[4], nullptr, 16);

  FILE* f = fopen(argv[1], "rb");
  if (!f) {
    fprintf(stderr, "cannot open %s\n", argv[1]);
    return 2;
  }
  size_t n = fread(wqx::TestMemory() + load, 1, 0x10000 - load, f);
  fclose(f);
  printf("%s: loaded %zu bytes at $%04X, start $%04X\n", argv[1], n, load, start);

  wqx::TestReset(start);
  uint16_t pc;
  // Each slice is one emulated second (5.12M cycles).
  if (!wqx::TestRunUntilTrap(600, &pc)) {
    printf("FAIL: no trap after 600 emulated seconds, pc=$%04X\n", pc);
    return 1;
  }
  if (pc != success) {
    printf("FAIL: trapped at $%04X (success is $%04X)\n", pc, success);
    return 1;
  }
  printf("PASS: reached success trap at $%04X\n", pc);
  return 0;
}
