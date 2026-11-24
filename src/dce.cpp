#include "stella_opt/dce.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace stella_ir {
namespace {

constexpr size_t kNpos = std::numeric_limits<size_t>::max();

bool has_side_effect(Op op) {
  return op == Op::Call || op == Op::Run || op == Op::Runtime ||
         op == Op::Div || op == Op::Rem;
}

struct DefKey {
  size_t block = 0;
  unsigned char kind = 0;
  size_t idx = 0;
  bool operator==(const DefKey& o) const {
    return block == o.block && kind == o.kind && idx == o.idx;
  }
};

struct DefKeyHash {
  size_t operator()(const DefKey& d) const {
    return (d.block << 33) ^ (static_cast<size_t>(d.kind) << 32) ^ d.idx;
  }
};

struct Engine {
  Callable& c;
  std::unordered_map<std::string, DefKey> def_of;
  std::vector<std::vector<char>> phi_live;
  std::vector<std::vector<char>> ins_live;
  std::vector<DefKey> work;
  std::unordered_set<DefKey, DefKeyHash> in_work;
  size_t pos = 0;

  explicit Engine(Callable& callable) : c(callable) {
    phi_live.resize(c.blocks.size());
    ins_live.resize(c.blocks.size());
    for (size_t b = 0; b < c.blocks.size(); ++b) {
      phi_live[b].assign(c.blocks[b].phis.size(), 0);
      ins_live[b].assign(c.blocks[b].instructions.size(), 0);
    }
    scan();
  }

  void scan() {
    for (size_t b = 0; b < c.blocks.size(); ++b) {
      Block& blk = c.blocks[b];
      for (size_t i = 0; i < blk.phis.size(); ++i) {
        const Phi& p = blk.phis[i];
        def_of.emplace(p.result.name, DefKey{b, 1, i});
      }
      for (size_t i = 0; i < blk.instructions.size(); ++i) {
        const Instruction& ins = blk.instructions[i];
        for (const Binding& r : ins.results)
          def_of.emplace(r.name, DefKey{b, 0, i});
      }
    }
  }

  void enqueue(const DefKey& d) {
    bool live = (d.kind == 0) ? ins_live[d.block][d.idx] : phi_live[d.block][d.idx];
    if (live || !in_work.insert(d).second) return;
    work.push_back(d);
  }

  void use_def(const Operand& o) {
    if (o.kind != Operand::Kind::Var) return;
    auto it = def_of.find(o.name);
    if (it != def_of.end()) enqueue(it->second);
  }

  void run() {
    for (size_t b = 0; b < c.blocks.size(); ++b) {
      const Block& blk = c.blocks[b];
      for (const Operand& a : blk.terminator.args) use_def(a);
      for (size_t i = 0; i < blk.instructions.size(); ++i)
        if (has_side_effect(blk.instructions[i].op)) enqueue({b, 0, i});
    }
    while (pos < work.size()) {
      const DefKey d = work[pos++];
      in_work.erase(d);
      if (d.kind == 0) {
        if (!ins_live[d.block][d.idx]) ins_live[d.block][d.idx] = 1;
        const Instruction& ins = c.blocks[d.block].instructions[d.idx];
        for (const Operand& a : ins.args) use_def(a);
      } else {
        if (!phi_live[d.block][d.idx]) phi_live[d.block][d.idx] = 1;
        const Phi& p = c.blocks[d.block].phis[d.idx];
        for (const Incoming& in : p.incoming) use_def(in.value);
      }
    }
    sweep();
  }

  void sweep() {
    for (size_t b = 0; b < c.blocks.size(); ++b) {
      Block& blk = c.blocks[b];
      {
        size_t w = 0;
        for (size_t i = 0; i < blk.phis.size(); ++i)
          if (phi_live[b][i]) {
            if (w != i) blk.phis[w] = std::move(blk.phis[i]);
            ++w;
          }
        blk.phis.resize(w);
      }
      {
        size_t w = 0;
        for (size_t i = 0; i < blk.instructions.size(); ++i)
          if (ins_live[b][i]) {
            if (w != i) blk.instructions[w] = std::move(blk.instructions[i]);
            ++w;
          }
        blk.instructions.resize(w);
      }
    }
  }
};

}  // namespace

void run_dce(Module& m) {
  if (m.form != Form::Ssa) return;
  for (Callable& c : m.callables) {
    if (c.blocks.empty()) continue;
    Engine e{c};
    e.run();
  }
}

}  // namespace stella_ir