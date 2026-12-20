#ifndef NC1020_H_
#define NC1020_H_

#include <stddef.h>
#include <stdint.h>
#include <string>
namespace wqx {
struct WqxRom {
    std::string romPath;
    std::string norFlashPath;
    std::string statesPath;
};
typedef struct WqxRom WqxRom;
extern void Initialize(WqxRom);
extern void Reset();
// Power-cycles the machine but keeps the in-memory flash (unlike Reset,
// which reloads flash from disk).
extern void ColdBoot();
extern void SetKey(uint8_t, bool);
extern void RunTimeSlice(uint32_t, bool);
extern bool CopyLcdBuffer(uint8_t*);
extern void LoadNC1020();
// Writes flash and state together (each atomically); false on any I/O error.
extern bool SaveNC1020();
extern bool SaveStatesTo(const std::string&);
// Writes flash and state as a pair to the given files (each atomically).
extern bool SaveNC1020To(const std::string& states, const std::string& nor);
// Loads a pair written by SaveNC1020To. On failure (missing, wrong size or
// version) the running machine is left untouched and false is returned.
extern bool LoadNC1020From(const std::string& states, const std::string& nor);
// Beeper (speaker) output. The CPU runs at kCpuHz; each RunTimeSlice(ms)
// covers cycles [0, ms * kCpuHz / 1000) and records the speaker level
// changes in it, with the cycle they happened at (in order; a stray edge
// may lie slightly past the end).
constexpr uint32_t kCpuHz = 5120000;
constexpr size_t kMaxBeeperEdges = 16384;
struct BeeperEdge {
    uint32_t cycle;
    bool level;
};
// Edges recorded by the last RunTimeSlice call.
extern const BeeperEdge* BeeperEdges(size_t* count);
// Current speaker level.
extern bool BeeperLevel();
// Counts flash program/erase operations since start-up.
extern uint32_t NorWriteCount();
#ifdef NC1020_CPU_TEST
extern uint8_t* TestMemory();
extern void TestReset(uint16_t pc);
extern bool TestRunUntilTrap(uint32_t max_slices, uint16_t* trap_pc);
#endif
#ifdef NC1020_PROFILE
extern void PrintProfile();
#endif

}

#endif /* NC1020_H_ */
