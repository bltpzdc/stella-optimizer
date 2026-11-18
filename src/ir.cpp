// Graph helpers over the IR model.

#include "stella_opt/ir.hpp"

namespace stella_ir {

std::string_view to_string(Type t) {
  switch (t) {
    case Type::I64: return "i64";
    case Type::Bool: return "bool";
    case Type::Ref: return "ref";
  }
  return "?";
}

std::optional<Type> parse_type(std::string_view s) {
  if (s == "i64") return Type::I64;
  if (s == "bool") return Type::Bool;
  if (s == "ref") return Type::Ref;
  return std::nullopt;
}

Callable* find_callable(Module& m, std::string_view name) {
  for (auto& c : m.callables)
    if (c.name == name) return &c;
  return nullptr;
}

const Callable* find_callable(const Module& m, std::string_view name) {
  for (const auto& c : m.callables)
    if (c.name == name) return &c;
  return nullptr;
}

Block* find_block(Callable& c, std::string_view name) {
  for (auto& b : c.blocks)
    if (b.name == name) return &b;
  return nullptr;
}

const Block* find_block(const Callable& c, std::string_view name) {
  for (const auto& b : c.blocks)
    if (b.name == name) return &b;
  return nullptr;
}

std::vector<std::string_view> successors(const Block& b) {
  switch (b.terminator.kind) {
    case TermKind::Jump: return {b.terminator.target};
    case TermKind::Branch: return {b.terminator.then, b.terminator.els};
    default: return {};
  }
}

std::vector<std::string_view> predecessors(const Callable& c, const Block& b) {
  std::vector<std::string_view> result;
  for (const auto& p : c.blocks)
    for (std::string_view s : successors(p))
      if (s == b.name) result.push_back(p.name);
  return result;
}

}  // namespace stella_ir