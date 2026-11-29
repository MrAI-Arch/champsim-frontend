// Shared 64-byte ChampSim reader and frontend rules.
#pragma once

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>
#include <cerrno>
#include <csignal>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// ---------------- ChampSim trace 格式 ----------------
struct input_instr {
  uint64_t ip;
  uint8_t is_branch;
  uint8_t branch_taken;
  uint8_t destination_registers[2];
  uint8_t source_registers[4];
  uint64_t destination_memory[2];
  uint64_t source_memory[4];
};
static_assert(sizeof(input_instr) == 64, "ChampSim input_instr 应为 64 字节");

static uint8_t REG_STACK_POINTER = 6;
static uint8_t REG_FLAGS = 25;
static uint8_t REG_INSTRUCTION_POINTER = 26;

// SPEC26 reserves 6/25/26; general-purpose IDs in registers.tsv vary by run.
// Also accept explicit special-register mappings from other trace producers.
static void load_register_map(const std::string& path) {
  if (path.empty()) return;
  std::ifstream file(path);
  if (!file) throw std::runtime_error("Cannot open register map: " + path);
  std::string line;
  while (std::getline(file, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream row(line);
    unsigned id;
    std::string name;
    if (!(row >> id >> name) || id == 0 || id > 255)
      throw std::runtime_error("Malformed register map: " + line);
    if (name == "rsp" || name == "esp" || name == "sp") REG_STACK_POINTER = id;
    if (name == "rflags" || name == "eflags" || name == "flags" || name == "gflags") REG_FLAGS = id;
    if (name == "rip" || name == "eip" || name == "ip") REG_INSTRUCTION_POINTER = id;
  }
  if (REG_STACK_POINTER == REG_FLAGS || REG_FLAGS == REG_INSTRUCTION_POINTER ||
      REG_STACK_POINTER == REG_INSTRUCTION_POINTER)
    throw std::runtime_error("Special register IDs must be distinct");
}

enum Kind : uint8_t { NONE = 0, COND, DJMP, DCALL, IND, ICALL, RET, OTHER_BR, NUM_KIND };
[[maybe_unused]] static const char* kind_name[NUM_KIND] = {"none", "conditional", "direct_jump", "direct_call",
                                          "indirect", "indirect_call", "return", "other_branch"};

struct Instr {
  uint64_t ip;
  Kind kind;
  bool taken;
};

// 与 ChampSim ooo_model_instr 构造函数中的分支分类规则一致
static Instr decode(const input_instr& r) {
  if (r.is_branch > 1 || r.branch_taken > 1)
    throw std::runtime_error("Invalid branch flag; expected 64-byte ChampSim records");
  if (!r.is_branch) return Instr{r.ip, NONE, false};
  bool writes_sp = false, writes_ip = false, reads_sp = false, reads_flags = false, reads_ip = false,
       reads_other = false;
  for (auto d : r.destination_registers) {
    if (d == REG_STACK_POINTER) writes_sp = true;
    if (d == REG_INSTRUCTION_POINTER) writes_ip = true;
  }
  for (auto s : r.source_registers) {
    if (s == 0) continue;
    if (s == REG_STACK_POINTER) reads_sp = true;
    else if (s == REG_FLAGS) reads_flags = true;
    else if (s == REG_INSTRUCTION_POINTER) reads_ip = true;
    else reads_other = true;
  }
  Instr in{r.ip, NONE, false};
  if (!reads_sp && !reads_flags && writes_ip && !reads_other) {
    in.kind = DJMP; in.taken = true;
  } else if (!reads_sp && !reads_flags && writes_ip && reads_other) {
    in.kind = IND; in.taken = true;
  } else if (!reads_sp && reads_ip && !writes_sp && writes_ip && reads_flags && !reads_other) {
    in.kind = COND; in.taken = r.branch_taken != 0;
  } else if (reads_sp && reads_ip && writes_sp && writes_ip && !reads_flags && !reads_other) {
    in.kind = DCALL; in.taken = true;
  } else if (reads_sp && reads_ip && writes_sp && writes_ip && !reads_flags && reads_other) {
    in.kind = ICALL; in.taken = true;
  } else if (reads_sp && !reads_ip && writes_sp && writes_ip) {
    in.kind = RET; in.taken = true;
  } else if (writes_ip) {
    in.kind = OTHER_BR; in.taken = r.branch_taken != 0;
  } else {
    throw std::runtime_error("Branch has no IP destination; check --register-map / trace format");
  }
  return in;
}

static bool is_taken_branch(const Instr& in) { return in.kind != NONE && in.taken; }

// ---------------- 稳定表 ----------------
struct BiasTable {
  unsigned entries, maxc, T;
  std::vector<uint8_t> ctr, dir;
  std::unordered_map<uint64_t, std::pair<uint8_t, uint8_t>> ideal;  // pc -> (ctr, dir)
  BiasTable(unsigned e, unsigned bits, unsigned t) : entries(e), maxc((1u << bits) - 1), T(t) {
    if (entries) { ctr.assign(entries, 0); dir.assign(entries, 0); }
  }
  static uint64_t hash(uint64_t pc) {
    pc ^= pc >> 17; pc *= 0xed5ad4bbULL; pc ^= pc >> 11; pc *= 0xac4c1b51ULL; pc ^= pc >> 15;
    return pc;
  }
  // 当前状态下，这条分支按实际方向走是否算"稳定"
  bool stable(uint64_t pc, bool taken) const {
    if (entries) {
      size_t i = hash(pc) % entries;
      return ctr[i] >= T && (dir[i] != 0) == taken;
    }
    auto it = ideal.find(pc);
    if (it == ideal.end()) return false;
    return it->second.first >= T && (it->second.second != 0) == taken;
  }
  void update(uint64_t pc, bool taken) {
    uint8_t *c, *d;
    if (entries) {
      size_t i = hash(pc) % entries; c = &ctr[i]; d = &dir[i];
    } else {
      auto& e = ideal[pc]; c = &e.first; d = &e.second;
    }
    if ((*d != 0) == taken) { if (*c < maxc) (*c)++; }
    else { *c = 0; *d = taken ? 1 : 0; }
  }
};

// ---------------- trace 读取 ----------------
struct Reader {
  FILE* f = nullptr;
  pid_t child = -1;
  bool eof = false;
  std::array<char, 1 << 20> buffer{};
  explicit Reader(const std::string& path) {
    auto ends = [&](const char* s) {
      size_t n = std::strlen(s);
      return path.size() >= n && path.compare(path.size() - n, n, s) == 0;
    };
    if (!std::filesystem::is_regular_file(path))
      throw std::runtime_error("Trace does not exist: " + path);
    if (ends(".xz") || ends(".gz")) {
      int descriptors[2];
      if (pipe(descriptors) != 0) throw std::runtime_error("pipe failed");
      child = fork();
      if (child < 0) {
        close(descriptors[0]); close(descriptors[1]);
        throw std::runtime_error("fork failed");
      }
      if (child == 0) {
        dup2(descriptors[1], STDOUT_FILENO);
        close(descriptors[0]); close(descriptors[1]);
        // No shell interpolation; filenames may contain quotes or metacharacters.
        if (ends(".xz")) execlp("xz", "xz", "-T1", "-dc", "--", path.c_str(), nullptr);
        else execlp("gzip", "gzip", "-dc", "--", path.c_str(), nullptr);
        _exit(127);
      }
      close(descriptors[1]);
      f = fdopen(descriptors[0], "rb");
    } else f = std::fopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("Cannot open trace: " + path);
    setvbuf(f, buffer.data(), _IOFBF, buffer.size());
  }
  void finish(bool bounded) {
    if (f) { std::fclose(f); f = nullptr; }
    if (child > 0) {
      int status = 0;
      pid_t result;
      do { result = waitpid(child, &status, 0); } while (result < 0 && errno == EINTR);
      child = -1;
      if (result < 0) throw std::runtime_error("waitpid failed");
      bool expected_pipe = bounded && WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE;
      if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0) && !expected_pipe)
        throw std::runtime_error("Trace decompressor failed (status " + std::to_string(status) + ")");
    }
  }
  ~Reader() { try { finish(true); } catch (...) {} }
  bool next(Instr& out) {
    if (eof) return false;
    input_instr r;
    const size_t n = std::fread(&r, 1, sizeof(r), f);
    if (std::ferror(f)) throw std::runtime_error("Trace read failed");
    if (n != sizeof(r)) {
      eof = true;
      if (n) throw std::runtime_error("Truncated 64-byte ChampSim record");
      finish(false);
      return false;
    }
    out = decode(r);
    return true;
  }
};

static inline uint64_t mix(uint64_t h, uint64_t v) {
  h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
  return h;
}

// 普通取指块与 K-taken 基线的流式统计
struct BaselineSeg {
  unsigned W, B; bool aligned;
  uint64_t blocks = 0;
  // Each baseline owns its cycle boundaries; a width split creates a new window.
  std::array<uint64_t, 3> cycles{0, 0, 0};
  std::array<unsigned, 3> cyc_blocks{0, 0, 0}, cyc_instr{0, 0, 0};
  std::array<uint64_t, 3> start{}, wend{};
  std::array<bool, 3> prev_taken{};
  BaselineSeg(unsigned w, unsigned b, bool a) : W(w), B(b), aligned(a) {}
  void push(const Instr& in) {
    for (unsigned K = 1; K <= 2; K++) {
      bool next_block = cyc_instr[K] == 0 || prev_taken[K] || in.ip >= wend[K] || in.ip < start[K];
      if (cyc_instr[K] == W || (next_block && cyc_blocks[K] == K)) {
        cycles[K]++;
        cyc_instr[K] = cyc_blocks[K] = 0;
        next_block = true;
      }
      if (next_block) {
        cyc_blocks[K]++;
        if (K == 1) blocks++;
        start[K] = in.ip;
        wend[K] = aligned ? (in.ip & ~(uint64_t)(B - 1)) + B : in.ip + B;
      }
      cyc_instr[K]++;
      prev_taken[K] = is_taken_branch(in);
    }
  }
  void finish() {
    for (unsigned K = 1; K <= 2; K++) if (cyc_blocks[K]) { cycles[K]++; cyc_blocks[K] = 0; cyc_instr[K] = 0; }
  }
};

