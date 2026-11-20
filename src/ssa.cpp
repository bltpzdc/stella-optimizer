#include "stella_opt/ssa.hpp"

#include <algorithm>
#include <cstddef>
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

struct Dominators {
  std::vector<size_t> idom;
  std::vector<std::vector<size_t>> children;
};

Dominators compute_dominators(const Graph& g) {
  const size_t n = g.blocks.size();
  Dominators d;
  d.idom.assign(n, kNpos);
  d.children.assign(n, {});

  std::vector<size_t> post;
  std::vector<unsigned char> seen(n, 0);
  std::vector<std::pair<size_t, size_t>> work{{g.entry, 0}};
  seen[g.entry] = 1;
  while (!work.empty()) {
    auto& [b, k] = work.back();
    if (k < g.succ[b].size()) {
      size_t s = g.succ[b][k++];
      if (!seen[s]) {
        seen[s] = 1;
        work.push_back({s, 0});
      }
    } else {
      post.push_back(b);
      work.pop_back();
    }
  }

  std::vector<size_t> rponum(n, kNpos);
  size_t num = 0;
  for (auto it = post.rbegin(); it != post.rend(); ++it) rponum[*it] = num++;

  auto intersect = [&](size_t a, size_t b) {
    while (a != b) {
      while (rponum[a] > rponum[b]) a = d.idom[a];
      while (rponum[b] > rponum[a]) b = d.idom[b];
    }
    return a;
  };

  d.idom[g.entry] = g.entry;
  bool changed = true;
  while (changed) {
    changed = false;
    for (auto it = post.rbegin(); it != post.rend(); ++it) {
      size_t b = *it;
      if (b == g.entry) continue;
      size_t new_idom = kNpos;
      for (size_t p : g.pred[b])
        if (d.idom[p] != kNpos)
          new_idom = (new_idom == kNpos) ? p : intersect(new_idom, p);
      if (new_idom != kNpos && new_idom != d.idom[b]) {
        d.idom[b] = new_idom;
        changed = true;
      }
    }
  }

  for (size_t b = 0; b < n; ++b)
    if (b != g.entry && d.idom[b] != kNpos) d.children[d.idom[b]].push_back(b);
  return d;
}

void compute_df(const Graph& g, const Dominators& d, size_t x,
                std::vector<std::vector<size_t>>& df) {
  for (size_t y : g.succ[x])
    if (d.idom[y] != kNpos && d.idom[y] != x) df[x].push_back(y);
  for (size_t c : d.children[x]) {
    compute_df(g, d, c, df);
    for (size_t y : df[c])
      if (d.idom[y] != kNpos && d.idom[y] != x) df[x].push_back(y);
  }
}

void convert(Callable& c) {
  if (c.blocks.empty()) return;

  Graph g{c};
  Dominators d = compute_dominators(g);

  std::vector<std::vector<size_t>> df(g.blocks.size());
  compute_df(g, d, g.entry, df);
  for (auto& v : df) {
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
  }

  std::unordered_map<std::string, std::vector<size_t>> defsites;
  std::unordered_map<std::string, Type> var_type;
  std::unordered_map<std::string, size_t> usesites;
  auto add_def = [&](std::string_view name, Type t, size_t b) {
    auto& v = defsites[std::string(name)];
    if (v.empty() || v.back() != b) v.push_back(b);
    var_type.emplace(std::string(name), t);
  };
  auto use_name = [&](std::string_view name) { ++usesites[std::string(name)]; };
  for (const auto& p : c.params) add_def(p.name, p.type, g.entry);
  for (size_t b = 0; b < g.blocks.size(); ++b) {
    const Block& blk = *g.blocks[b];
    for (const auto& ins : blk.instructions) {
      for (const auto& r : ins.results) add_def(r.name, r.type, b);
      for (const auto& a : ins.args)
        if (a.kind == Operand::Kind::Var) use_name(a.name);
    }
    for (const auto& ph : blk.phis) {
      add_def(ph.result.name, ph.result.type, b);
      for (const auto& in : ph.incoming)
        if (in.value.kind == Operand::Kind::Var) use_name(in.value.name);
    }
    for (const auto& a : blk.terminator.args)
      if (a.kind == Operand::Kind::Var) use_name(a.name);
  }

  std::vector<std::vector<std::string>> block_phi_var(g.blocks.size());
  std::vector<std::string> vars;
  vars.reserve(defsites.size());
  for (const auto& [v, _] : defsites) vars.push_back(v);
  std::sort(vars.begin(), vars.end());
  for (const std::string& var : vars) {
    if (defsites.at(var).size() < 2 || usesites.count(var) == 0) continue;
    const Type t = var_type.at(var);
    std::vector<size_t> work = defsites.at(var);
    std::unordered_set<size_t> known(work.begin(), work.end());
    while (!work.empty()) {
      const size_t n = work.back();
      work.pop_back();
      for (size_t y : df[n]) {
        Block& by = *g.blocks[y];
        const bool has_phi =
            std::any_of(by.phis.begin(), by.phis.end(),
                        [&](const Phi& p) { return p.result.name == var; });
        if (!has_phi) {
          by.phis.push_back(Phi{{var, t}, {}});
          block_phi_var[y].push_back(var);
        }
        if (known.insert(y).second) work.push_back(y);
      }
    }
  }

  std::unordered_set<std::string> reserved;
  for (const auto& p : c.params) reserved.insert(p.name);
  for (const auto& l : c.locals) reserved.insert(l.name);
  for (const auto& b : g.blocks) {
    for (const auto& ph : b->phis) reserved.insert(ph.result.name);
    for (const auto& ins : b->instructions) {
      for (const auto& r : ins.results) reserved.insert(r.name);
      for (const auto& a : ins.args)
        if (a.kind == Operand::Kind::Var) reserved.insert(a.name);
    }
    for (const auto& a : b->terminator.args)
      if (a.kind == Operand::Kind::Var) reserved.insert(a.name);
  }

  std::unordered_map<std::string, size_t> counter;
  std::unordered_map<std::string, std::vector<std::string>> stack;

  auto fresh = [&](const std::string& var) {
    size_t n = counter[var]++;
    std::string name = (n == 0) ? var : var + "_" + std::to_string(n);
    while (name != var && reserved.count(name))
      name = var + "_" + std::to_string(counter[var]++);
    return name;
  };
  auto top = [&](const std::string& var) -> std::optional<std::string> {
    auto it = stack.find(var);
    return (it != stack.end() && !it->second.empty())
               ? std::optional<std::string>{it->second.back()}
               : std::nullopt;
  };

  auto rename_block = [&](size_t b, auto&& self) -> void {
    std::vector<std::pair<std::string, size_t>> undo;
    auto push = [&](const std::string& var) {
      undo.push_back({var, stack[var].size()});
      stack[var].push_back(fresh(var));
      return stack[var].back();
    };
    auto rename_var = [&](Operand& op) {
      if (op.kind != Operand::Kind::Var) return;
      std::optional<std::string> cur = top(op.name);
      if (cur) op.name = *cur;
    };
    auto push_name = [&](std::string& name) { name = push(name); };

    Block& blk = *g.blocks[b];

    for (size_t pos = 0; pos < blk.phis.size(); ++pos)
      push_name(blk.phis[pos].result.name);

    for (auto& ins : blk.instructions) {
      for (auto& a : ins.args) rename_var(a);
      for (auto& r : ins.results) push_name(r.name);
    }

    for (auto& a : blk.terminator.args) rename_var(a);

    for (size_t s : g.succ[b]) {
      Block& bs = *g.blocks[s];
      for (size_t pos = 0; pos < bs.phis.size(); ++pos) {
        const std::string& var = block_phi_var[s][pos];
        std::optional<std::string> cur = top(var);
        if (!cur) continue;
        auto it = std::find_if(bs.phis[pos].incoming.begin(),
                               bs.phis[pos].incoming.end(),
                               [&](const Incoming& in) {
                                 return in.pred == g.blocks[b]->name;
                               });
        Operand val;
        val.kind = Operand::Kind::Var;
        val.name = *cur;
        if (it == bs.phis[pos].incoming.end())
          bs.phis[pos].incoming.push_back(Incoming{g.blocks[b]->name, val});
        else
          it->value = val;
      }
    }

    for (size_t ch : d.children[b]) self(ch, self);

    for (const auto& [var, depth] : undo) stack[var].resize(depth);
  };

  std::vector<std::pair<std::string, size_t>> param_undo;
  for (const auto& p : c.params) {
    param_undo.push_back({p.name, stack[p.name].size()});
    stack[p.name].push_back(fresh(p.name));
  }

  rename_block(g.entry, rename_block);

  for (const auto& [var, depth] : param_undo) stack[var].resize(depth);

  for (size_t b = 0; b < g.blocks.size(); ++b) {
    if (d.idom[b] == kNpos) {
      Block& blk = *g.blocks[b];
      std::vector<std::pair<std::string, size_t>> undo;
      auto push = [&](const std::string& var) {
        undo.push_back({var, stack[var].size()});
        stack[var].push_back(fresh(var));
        return stack[var].back();
      };
      for (size_t pos = 0; pos < blk.phis.size(); ++pos)
        blk.phis[pos].result.name = push(blk.phis[pos].result.name);
      for (auto& ins : blk.instructions) {
        for (auto& a : ins.args)
          if (std::optional<std::string> cur = top(a.name))
            if (a.kind == Operand::Kind::Var) a.name = *cur;
        for (auto& r : ins.results) r.name = push(r.name);
      }
      for (auto& a : blk.terminator.args)
        if (std::optional<std::string> cur = top(a.name))
          if (a.kind == Operand::Kind::Var) a.name = *cur;
      for (const auto& [var, depth] : undo) stack[var].resize(depth);
    }
  }

  c.locals.clear();
}

} // namespace

void build_ssa(Module& m) {
  if (m.form != Form::Cfg) return;
  for (auto& c : m.callables) convert(c);
  m.form = Form::Ssa;
}

} // namespace stella_ir
