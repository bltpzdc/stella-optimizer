#include "stella_opt/sccp.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace stella_ir {
namespace {

constexpr size_t kNpos = std::numeric_limits<size_t>::max();

struct Graph {
  Callable& c;
  std::unordered_map<std::string, size_t> index;
  std::vector<Block*> blocks;
  std::vector<std::vector<size_t>> succ;
  std::vector<std::vector<size_t>> pred;
  size_t entry = 0;

  explicit Graph(Callable& callable) : c(callable) {
    for (auto& b : c.blocks) {
      index.emplace(b.name, blocks.size());
      blocks.push_back(&b);
    }
    succ.resize(blocks.size());
    pred.resize(blocks.size());
    for (size_t i = 0; i < blocks.size(); ++i)
      for (std::string_view s : successors(*blocks[i])) {
        auto it = index.find(std::string(s));
        if (it != index.end()) {
          succ[i].push_back(it->second);
          pred[it->second].push_back(i);
        }
      }
    entry = index.at(c.entry);
  }

  size_t index_of(std::string_view name) const {
    auto it = index.find(std::string(name));
    return it == index.end() ? kNpos : it->second;
  }
};

enum class Lattice : std::uint8_t { Undef, Const, Top };

struct ConstVal {
  bool is_i64 = true;
  int64_t i = 0;
  bool b = false;
};

bool operator==(const ConstVal& x, const ConstVal& y) {
  return x.is_i64 == y.is_i64 && (x.is_i64 ? x.i == y.i : x.b == y.b);
}

struct LVal {
  Lattice lat = Lattice::Undef;
  ConstVal c;
};

bool operator==(const LVal& x, const LVal& y) {
  return x.lat == y.lat && (x.lat != Lattice::Const || x.c == y.c);
}

struct UseSite {
  enum class Kind : std::uint8_t { InsArg, PhiIn, TermArg } kind;
  size_t block = 0;
  size_t idx = 0;
  size_t arg = 0;
};

struct DefId {
  enum class Kind : std::uint8_t { Phi, Ins, Term } kind;
  size_t block = 0;
  size_t seq = 0;
  bool operator==(const DefId& o) const {
    return kind == o.kind && block == o.block && seq == o.seq;
  }
};

struct DefIdHash {
  size_t operator()(const DefId& d) const {
    return (static_cast<size_t>(d.kind) << 62) ^ (d.block << 31) ^ d.seq;
  }
};

bool fits_i64(__int128 v) {
  return v >= static_cast<__int128>(std::numeric_limits<int64_t>::min()) &&
         v <= static_cast<__int128>(std::numeric_limits<int64_t>::max());
}

std::optional<ConstVal> fold(Op op, const std::vector<ConstVal>& cs) {
  switch (op) {
    case Op::Copy:
      if (cs.size() != 1) return std::nullopt;
      return cs[0];
    case Op::Add:
    case Op::Sub:
    case Op::Mul: {
      if (cs.size() != 2 || !cs[0].is_i64 || !cs[1].is_i64) return std::nullopt;
      const __int128 a = cs[0].i;
      const __int128 b = cs[1].i;
      const __int128 r = (op == Op::Add) ? a + b : (op == Op::Sub) ? a - b : a * b;
      if (!fits_i64(r)) return std::nullopt;
      return ConstVal{true, static_cast<int64_t>(r), false};
    }
    case Op::Div:
    case Op::Rem: {
      if (cs.size() != 2 || !cs[0].is_i64 || !cs[1].is_i64) return std::nullopt;
      if (cs[1].i == 0) return std::nullopt;
      const __int128 a = cs[0].i;
      const __int128 b = cs[1].i;
      if (op == Op::Div) {
        const __int128 q = a / b;
        if (!fits_i64(q)) return std::nullopt;
        return ConstVal{true, static_cast<int64_t>(q), false};
      }
      return ConstVal{true, static_cast<int64_t>(a % b), false};
    }
    case Op::Eq:
    case Op::Ne:
    case Op::Lt:
    case Op::Le:
    case Op::Gt:
    case Op::Ge: {
      if (cs.size() != 2 || !cs[0].is_i64 || !cs[1].is_i64) return std::nullopt;
      const int64_t a = cs[0].i;
      const int64_t b = cs[1].i;
      bool r = false;
      switch (op) {
        case Op::Eq: r = a == b; break;
        case Op::Ne: r = a != b; break;
        case Op::Lt: r = a < b; break;
        case Op::Le: r = a <= b; break;
        case Op::Gt: r = a > b; break;
        case Op::Ge: r = a >= b; break;
        default: break;
      }
      return ConstVal{false, 0, r};
    }
    case Op::Not:
      if (cs.size() != 1) return std::nullopt;
      if (!cs[0].is_i64) return ConstVal{false, 0, !cs[0].b};
      return ConstVal{true, ~cs[0].i, false};
    case Op::And:
    case Op::Or:
    case Op::Xor: {
      if (cs.size() != 2 || cs[0].is_i64 != cs[1].is_i64) return std::nullopt;
      if (cs[0].is_i64) {
        const int64_t a = cs[0].i;
        const int64_t b = cs[1].i;
        const int64_t r = (op == Op::And) ? a & b : (op == Op::Or) ? a | b : a ^ b;
        return ConstVal{true, r, false};
      }
      const bool a = cs[0].b;
      const bool b = cs[1].b;
      const bool r = (op == Op::And) ? (a && b) : (op == Op::Or) ? (a || b) : (a != b);
      return ConstVal{false, 0, r};
    }
    case Op::Call:
    case Op::Run:
    case Op::Runtime:
      break;
  }
  return std::nullopt;
}

struct Engine {
  Callable& c;
  Graph g;
  std::unordered_map<std::string, LVal> lat;
  std::unordered_map<std::string, std::vector<UseSite>> uses;
  std::vector<unsigned char> exec;
  std::vector<DefId> ssa_wl;
  std::unordered_set<DefId, DefIdHash> in_wl;
  size_t wl_pos = 0;

  explicit Engine(Callable& callable) : c(callable), g(callable) {
    exec.assign(g.blocks.size(), 0);
    collect_uses();
    for (const auto& p : c.params) lat[p.name] = {Lattice::Top, {}};
  }

  void collect_uses() {
    for (size_t b = 0; b < g.blocks.size(); ++b) {
      Block& blk = *g.blocks[b];
      for (size_t i = 0; i < blk.phis.size(); ++i)
        for (size_t a = 0; a < blk.phis[i].incoming.size(); ++a)
          if (blk.phis[i].incoming[a].value.kind == Operand::Kind::Var)
            uses[blk.phis[i].incoming[a].value.name].push_back(
                {UseSite::Kind::PhiIn, b, i, a});
      for (size_t i = 0; i < blk.instructions.size(); ++i)
        for (size_t a = 0; a < blk.instructions[i].args.size(); ++a)
          if (blk.instructions[i].args[a].kind == Operand::Kind::Var)
            uses[blk.instructions[i].args[a].name].push_back(
                {UseSite::Kind::InsArg, b, i, a});
      for (size_t a = 0; a < blk.terminator.args.size(); ++a)
        if (blk.terminator.args[a].kind == Operand::Kind::Var)
          uses[blk.terminator.args[a].name].push_back(
              {UseSite::Kind::TermArg, b, 0, a});
    }
  }

  void enqueue_def(const DefId& d) {
    if (in_wl.insert(d).second) ssa_wl.push_back(d);
  }

  void enqueue_users(const std::string& name) {
    auto it = uses.find(name);
    if (it == uses.end()) return;
    for (const UseSite& s : it->second) {
      switch (s.kind) {
        case UseSite::Kind::InsArg:
          enqueue_def({DefId::Kind::Ins, s.block, s.idx});
          break;
        case UseSite::Kind::PhiIn:
          enqueue_def({DefId::Kind::Phi, s.block, s.idx});
          break;
        case UseSite::Kind::TermArg:
          enqueue_def({DefId::Kind::Term, s.block, 0});
          break;
      }
    }
  }

  LVal value_of(const Operand& o) {
    switch (o.kind) {
      case Operand::Kind::I64: {
        int64_t v = 0;
        const char* p = o.i64.data();
        auto [end, ec] = std::from_chars(p, p + o.i64.size(), v);
        if (ec != std::errc{} || end != p + o.i64.size())
          return {Lattice::Top, {}};
        return {Lattice::Const, {true, v, false}};
      }
      case Operand::Kind::Bool:
        return {Lattice::Const, {false, 0, o.boolean}};
      case Operand::Kind::Var: {
        auto it = lat.find(o.name);
        return it == lat.end() ? LVal{} : it->second;
      }
    }
    return {};
  }

  bool update(const std::string& name, const LVal& v) {
    auto it = lat.find(name);
    if (it != lat.end() && it->second == v) return false;
    lat[name] = v;
    return true;
  }

  void mark_executable(size_t b) {
    if (exec[b]) return;
    exec[b] = 1;
    for (size_t i = 0; i < g.blocks[b]->phis.size(); ++i)
      enqueue_def({DefId::Kind::Phi, b, i});
    for (size_t i = 0; i < g.blocks[b]->instructions.size(); ++i)
      enqueue_def({DefId::Kind::Ins, b, i});
    enqueue_def({DefId::Kind::Term, b, 0});
  }

  void try_mark(std::string_view name) {
    size_t s = g.index_of(name);
    if (s != kNpos) mark_executable(s);
  }

  void eval_edges(size_t b) {
    const Terminator& t = g.blocks[b]->terminator;
    switch (t.kind) {
      case TermKind::Jump:
        try_mark(t.target);
        break;
      case TermKind::Branch: {
        const LVal v = value_of(t.args.at(0));
        if (v.lat == Lattice::Const && !v.c.is_i64) {
          try_mark(v.c.b ? t.then : t.els);
        } else {
          try_mark(t.then);
          try_mark(t.els);
        }
        break;
      }
      default:
        break;
    }
  }

  void eval_phi(size_t b, size_t i) {
    const Phi& phi = g.blocks[b]->phis[i];
    LVal res;
    bool have = false;
    for (const Incoming& in : phi.incoming) {
      size_t p = g.index_of(in.pred);
      if (p == kNpos || !exec[p]) continue;
      const LVal v = value_of(in.value);
      if (v.lat == Lattice::Top) {
        res = {Lattice::Top, {}};
        break;
      }
      if (v.lat == Lattice::Const) {
        if (!have) {
          res = {Lattice::Const, v.c};
          have = true;
        } else if (v.c != res.c) {
          res = {Lattice::Top, {}};
          break;
        }
      }
    }
    if (res.lat != Lattice::Top && !have) res = {};
    if (update(phi.result.name, res)) enqueue_users(phi.result.name);
  }

  void eval_ins(size_t b, size_t i) {
    Instruction& ins = g.blocks[b]->instructions[i];
    if (ins.op == Op::Call || ins.op == Op::Run || ins.op == Op::Runtime) {
      for (const Binding& r : ins.results) update(r.name, {Lattice::Top, {}});
      return;
    }
    if (ins.results.size() != 1) {
      for (const Binding& r : ins.results) update(r.name, {Lattice::Top, {}});
      return;
    }
    bool has_top = false;
    bool has_undef = false;
    std::vector<ConstVal> cs;
    cs.reserve(ins.args.size());
    for (const Operand& a : ins.args) {
      const LVal v = value_of(a);
      if (v.lat == Lattice::Top) has_top = true;
      else if (v.lat == Lattice::Undef) has_undef = true;
      else cs.push_back(v.c);
    }
    LVal cand;
    if (has_top) {
      cand = {Lattice::Top, {}};
    } else if (has_undef) {
      cand = {};
    } else {
      std::optional<ConstVal> f = fold(ins.op, cs);
      cand = f ? LVal{Lattice::Const, *f} : LVal{Lattice::Top, {}};
    }
    if (update(ins.results[0].name, cand)) enqueue_users(ins.results[0].name);
  }

  void run() {
    mark_executable(g.entry);
    while (wl_pos < ssa_wl.size()) {
      const DefId d = ssa_wl[wl_pos++];
      in_wl.erase(d);
      if (d.kind == DefId::Kind::Term) {
        if (exec[d.block]) eval_edges(d.block);
        continue;
      }
      if (!exec[d.block]) continue;
      if (d.kind == DefId::Kind::Phi) eval_phi(d.block, d.seq);
      else eval_ins(d.block, d.seq);
    }
  }

  Operand make_lit(const ConstVal& cv) {
    Operand o;
    if (cv.is_i64) {
      o.kind = Operand::Kind::I64;
      o.i64 = std::to_string(cv.i);
    } else {
      o.kind = Operand::Kind::Bool;
      o.boolean = cv.b;
    }
    return o;
  }

  void rewrite() {
    for (const auto& [name, lv] : lat) {
      if (lv.lat != Lattice::Const) continue;
      auto it = uses.find(name);
      if (it == uses.end()) continue;
      const Operand lit = make_lit(lv.c);
      for (const UseSite& s : it->second) {
        switch (s.kind) {
          case UseSite::Kind::InsArg:
            g.blocks[s.block]->instructions[s.idx].args[s.arg] = lit;
            break;
          case UseSite::Kind::PhiIn:
            g.blocks[s.block]->phis[s.idx].incoming[s.arg].value = lit;
            break;
          case UseSite::Kind::TermArg:
            g.blocks[s.block]->terminator.args[s.arg] = lit;
            break;
        }
      }
    }
    for (size_t b = 0; b < g.blocks.size(); ++b) {
      if (!exec[b]) continue;
      Terminator& t = g.blocks[b]->terminator;
      if (t.kind != TermKind::Branch || t.args.at(0).kind != Operand::Kind::Bool)
        continue;
      t.kind = TermKind::Jump;
      t.target = t.args[0].boolean ? t.then : t.els;
      t.args.clear();
    }
    std::unordered_set<std::string> dead;
    std::vector<Block> alive;
    alive.reserve(g.blocks.size());
    for (size_t b = 0; b < g.blocks.size(); ++b) {
      if (exec[b]) alive.push_back(std::move(*g.blocks[b]));
      else dead.insert(g.blocks[b]->name);
    }
    for (Block& blk : alive)
      for (Phi& p : blk.phis)
        p.incoming.erase(
            std::remove_if(p.incoming.begin(), p.incoming.end(),
                           [&](const Incoming& in) { return dead.count(in.pred) != 0; }),
            p.incoming.end());
    c.blocks = std::move(alive);
  }
};

}  // namespace

void run_sccp(Module& m) {
  if (m.form != Form::Ssa) return;
  for (Callable& c : m.callables) {
    if (c.blocks.empty()) continue;
    Engine e{c};
    e.run();
    e.rewrite();
  }
}

}  // namespace stella_ir