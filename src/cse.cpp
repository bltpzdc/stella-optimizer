#include "stella_opt/cse.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace stella_ir {
namespace {

struct OperandKey {
  Operand::Kind kind = Operand::Kind::Var;
  std::string name;
  std::string i64;
  bool boolean = false;
  bool operator==(const OperandKey& o) const {
    return kind == o.kind && name == o.name && i64 == o.i64 && boolean == o.boolean;
  }
};

struct OpKey {
  Op op = Op::Copy;
  std::vector<OperandKey> args;
  std::vector<Type> types;
  bool operator==(const OpKey& o) const {
    return op == o.op && args == o.args && types == o.types;
  }
};

struct OpKeyHash {
  size_t operator()(const OpKey& k) const {
    size_t h = static_cast<size_t>(k.op);
    for (const OperandKey& a : k.args) {
      h ^= static_cast<size_t>(a.kind) + 0x9e3779b9u + (h << 6) + (h >> 2);
      h ^= std::hash<std::string>{}(a.name) + 0x9e3779b9u + (h << 6) + (h >> 2);
      h ^= std::hash<std::string>{}(a.i64) + 0x9e3779b9u + (h << 6) + (h >> 2);
    }
    for (Type t : k.types)
      h ^= static_cast<size_t>(t) + 0x9e3779b9u + (h << 6) + (h >> 2);
    return h;
  }
};

bool cse_eligible(Op op) {
  return op != Op::Copy && op != Op::Call && op != Op::Run && op != Op::Runtime;
}

OperandKey operand_key(const Operand& o) {
  OperandKey k;
  k.kind = o.kind;
  switch (o.kind) {
    case Operand::Kind::Var: k.name = o.name; break;
    case Operand::Kind::I64: k.i64 = o.i64; break;
    case Operand::Kind::Bool: k.boolean = o.boolean; break;
  }
  return k;
}

void process_block(Block& blk) {
  std::unordered_map<OpKey, std::vector<std::string>, OpKeyHash> avail;
  std::vector<Instruction> out;
  out.reserve(blk.instructions.size());
  for (const Instruction& ins : blk.instructions) {
    if (!cse_eligible(ins.op) || ins.results.empty()) {
      out.push_back(ins);
      continue;
    }
    OpKey key;
    key.op = ins.op;
    key.args.reserve(ins.args.size());
    for (const Operand& a : ins.args) key.args.push_back(operand_key(a));
    for (const Binding& r : ins.results) key.types.push_back(r.type);

    auto it = avail.find(key);
    if (it == avail.end()) {
      std::vector<std::string> names;
      names.reserve(ins.results.size());
      for (const Binding& r : ins.results) names.push_back(r.name);
      avail.emplace(std::move(key), std::move(names));
      out.push_back(ins);
      continue;
    }

    for (size_t j = 0; j < ins.results.size(); ++j) {
      Instruction cp;
      cp.op = Op::Copy;
      cp.args.push_back(
          Operand{Operand::Kind::Var, it->second[j], "", false});
      cp.results.push_back(ins.results[j]);
      out.push_back(std::move(cp));
    }
  }
  blk.instructions = std::move(out);
}

}  // namespace

void run_cse(Module& m) {
  if (m.form != Form::Ssa) return;
  for (Callable& c : m.callables)
    for (Block& blk : c.blocks) process_block(blk);
}

}  // namespace stella_ir