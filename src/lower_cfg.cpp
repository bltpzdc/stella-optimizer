#include "stella_opt/lower_cfg.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace stella_ir {
namespace {

struct Copy {
  Binding dst;
  Operand src;
};

Type oper_type(const Operand& o, const std::unordered_map<std::string, Type>& types) {
  switch (o.kind) {
    case Operand::Kind::I64: return Type::I64;
    case Operand::Kind::Bool: return Type::Bool;
    case Operand::Kind::Var: {
      auto it = types.find(o.name);
      return it == types.end() ? Type::I64 : it->second;
    }
  }
  return Type::I64;
}

Instruction make_copy(const Binding& dst, const Operand& src) {
  Instruction ins;
  ins.op = Op::Copy;
  ins.results.push_back(dst);
  ins.args.push_back(src);
  return ins;
}

void retarget(Terminator& t, std::string_view from, std::string_view to) {
  switch (t.kind) {
    case TermKind::Jump:
      if (t.target == from) t.target = to;
      break;
    case TermKind::Branch:
      if (t.then == from) t.then = to;
      if (t.els == from) t.els = to;
      break;
    default: break;
  }
}

std::vector<Instruction> resolve(std::vector<Copy> pending,
                                 std::unordered_map<std::string, Type>& types) {
  std::vector<Instruction> out;
  while (!pending.empty()) {
    bool progress = false;
    for (size_t i = 0; i < pending.size(); ++i) {
      const Copy& c = pending[i];
      bool read = false;
      for (size_t j = 0; j < pending.size() && !read; ++j)
        if (j != i && pending[j].src.kind == Operand::Kind::Var &&
            pending[j].src.name == c.dst.name)
          read = true;
      if (read) continue;
      out.push_back(make_copy(c.dst, c.src));
      pending.erase(pending.begin() + i);
      progress = true;
      break;
    }
    if (progress) continue;
    Copy c = pending.front();
    std::string name;
    for (size_t n = 1;; ++n) {
      name = "t" + std::to_string(n);
      if (!types.count(name)) break;
    }
    Binding t{name, oper_type(c.src, types)};
    types.emplace(name, t.type);
    out.push_back(make_copy(t, c.src));
    for (Copy& p : pending)
      if (p.src.kind == Operand::Kind::Var && p.src.name == c.src.name) {
        p.src.kind = Operand::Kind::Var;
        p.src.name = name;
      }
  }
  return out;
}

void convert(Callable& c) {
  if (c.blocks.empty()) return;

  std::unordered_map<std::string, size_t> index;
  for (size_t i = 0; i < c.blocks.size(); ++i) index.emplace(c.blocks[i].name, i);

  std::vector<std::vector<std::string>> succ(c.blocks.size());
  std::vector<std::vector<std::string>> pred(c.blocks.size());
  for (size_t i = 0; i < c.blocks.size(); ++i) {
    for (std::string_view s : successors(c.blocks[i])) {
      auto it = index.find(std::string(s));
      if (it == index.end() ||
          std::find(succ[i].begin(), succ[i].end(), s) != succ[i].end())
        continue;
      succ[i].push_back(std::string(s));
    }
  }
  for (size_t i = 0; i < c.blocks.size(); ++i)
    for (const std::string& s : succ[i]) {
      std::vector<std::string>& ps = pred[index.at(s)];
      if (std::find(ps.begin(), ps.end(), c.blocks[i].name) == ps.end())
        ps.push_back(c.blocks[i].name);
    }

  std::unordered_map<std::string, Type> types;
  for (const auto& p : c.params) types.emplace(p.name, p.type);
  for (const auto& b : c.blocks) {
    for (const auto& ph : b.phis) types.emplace(ph.result.name, ph.result.type);
    for (const auto& ins : b.instructions)
      for (const auto& r : ins.results) types.emplace(r.name, r.type);
  }

  struct EdgeCopies {
    size_t pred;
    size_t merge;
    std::vector<Copy> copies;
  };
  std::vector<EdgeCopies> edges;
  std::unordered_map<std::string, size_t> edge_at;
  for (size_t m = 0; m < c.blocks.size(); ++m)
    for (const auto& ph : c.blocks[m].phis)
      for (const auto& in : ph.incoming) {
        auto pit = index.find(in.pred);
        if (pit == index.end()) continue;
        const std::string key =
            std::to_string(pit->second) + "#" + std::to_string(m);
        auto eit = edge_at.find(key);
        if (eit == edge_at.end()) {
          eit = edge_at.emplace(key, edges.size()).first;
          edges.push_back(EdgeCopies{pit->second, m, {}});
        }
        edges[eit->second].copies.push_back(Copy{ph.result, in.value});
      }

  for (const EdgeCopies& ec : edges) {
    if (ec.copies.empty()) continue;
    const bool critical = succ[ec.pred].size() > 1 && pred[ec.merge].size() > 1;
    std::vector<Instruction> seq = resolve(ec.copies, types);
    if (!critical) {
      c.blocks[ec.pred].instructions.insert(c.blocks[ec.pred].instructions.end(),
                                            seq.begin(), seq.end());
      continue;
    }
    Block s;
    std::string name;
    for (size_t n = c.blocks.size() + 1;; ++n) {
      name = "e" + std::to_string(n);
      if (!index.count(name)) break;
    }
    s.name = name;
    s.instructions = std::move(seq);
    s.terminator.kind = TermKind::Jump;
    s.terminator.target = c.blocks[ec.merge].name;
    const std::string merge_name = s.terminator.target;
    c.blocks.push_back(std::move(s));
    const std::string split_name = c.blocks.back().name;
    index.emplace(split_name, c.blocks.size() - 1);
    retarget(c.blocks[ec.pred].terminator, merge_name, split_name);
    for (std::string& x : succ[ec.pred])
      if (x == merge_name) x = split_name;
    pred.push_back({c.blocks[ec.pred].name});
    succ.push_back({merge_name});
  }

  std::vector<Binding> locals;
  locals.reserve(types.size());
  for (const auto& [name, t] : types)
    if (std::none_of(c.params.begin(), c.params.end(),
                     [&](const Binding& p) { return p.name == name; }))
      locals.push_back(Binding{name, t});
  std::sort(locals.begin(), locals.end(),
            [](const Binding& a, const Binding& b) { return a.name < b.name; });
  c.locals = std::move(locals);

  for (auto& b : c.blocks) b.phis.clear();
}

}  // namespace

void lower_cfg(Module& m) {
  if (m.form != Form::Ssa) return;
  for (auto& c : m.callables) convert(c);
  m.form = Form::Cfg;
}

}  // namespace stella_ir