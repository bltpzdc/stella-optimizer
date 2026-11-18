// Stella IR v1: in-memory model (SIR text form).
// Only the graph forms (cfg, ssa) are supported; the functional form is not
// part of this project (chosen SSA exit: CFG).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace stella_ir {

enum class Type : std::uint8_t { I64, Bool, Ref };

std::string_view to_string(Type t);
std::optional<Type> parse_type(std::string_view s);

struct Binding {
  std::string name;  // value name without the '%' sigil
  Type type = Type::I64;
};

// Operand: a value name (SSA/CFG local) or a literal constant.
// i64 literals keep their original decimal spelling (e.g. "0", "-123").
struct Operand {
  enum class Kind : std::uint8_t { Var, I64, Bool };
  Kind kind = Kind::Var;
  std::string name;    // Var
  std::string i64;     // I64: decimal text
  bool boolean = false; // Bool
};

// Static JSON-like values of runtime attributes. Opaque for the optimizer:
// strings keep the original JsonString token (with quotes), so the printer
// reproduces them verbatim. Attributes contain no hidden local operands.
struct Static {
  enum class Kind : std::uint8_t { Str, Bool, Arr, Obj };
  Kind kind = Kind::Str;
  std::string raw;                      // Str: JsonString token, quotes included
  bool boolean = false;                 // Bool
  std::vector<Static> arr;              // Arr
  std::vector<std::pair<std::string, Static>> obj;  // Obj: key = raw JsonString
};

enum class Op : std::uint8_t {
  Copy, Add, Sub, Mul, Div, Rem,
  Eq, Ne, Lt, Le, Gt, Ge,
  Not, And, Or, Xor,
  Call, Run, Runtime,
};

constexpr bool is_scalar_op(Op op) {
  return op != Op::Call && op != Op::Run && op != Op::Runtime;
}

struct Incoming {
  std::string pred;  // predecessor block name (without '^')
  Operand value;
};

// A single- or multi-result instruction (call/run/runtime may have 0 results).
// Phi is a separate structure: it has no args and lives at the block start.
struct Instruction {
  Op op = Op::Copy;
  // Call: callee; Run: target. Both are callable names without '@'.
  std::string target;
  // Runtime: name of the runtime operation (raw JsonString? no - plain text
  // of the token without quotes is fine, it is printed back with quotes).
  std::string name;
  std::vector<Operand> args;
  std::vector<Binding> results;
  Static attributes;  // Runtime only
};

struct Phi {
  Binding result;
  std::vector<Incoming> incoming;
};

enum class TermKind : std::uint8_t {
  Jump, Branch,      // graph edges
  Return,            // ordinary function exit
  Tail, TailEntry,   // routine exits
  Resume,            // routine exit (continuation)
  Fail,              // error exit
};

struct Terminator {
  TermKind kind = TermKind::Jump;
  std::string target;                      // Jump/Tail: destination block / procedure
  std::string then, els;                   // Branch: two distinct blocks
  std::vector<Type> signature;             // TailEntry: types of the entry signature
  std::vector<Operand> args;               // Branch(1 bool), Return(1), Tail, TailEntry, Resume(1)
  std::string error;                       // Fail: raw JsonString token (with quotes)
};

struct Block {
  std::string name;  // without '^'
  std::vector<Phi> phis;
  std::vector<Instruction> instructions;
  Terminator terminator;
};

enum class Kind : std::uint8_t { Function, Routine };

struct Callable {
  Kind kind = Kind::Function;
  std::string name;  // without '@'
  std::vector<Binding> params;
  Type result = Type::I64;        // Function only
  std::vector<Binding> locals;    // CFG only
  std::string entry;              // entry block name, without '^'
  std::vector<Block> blocks;
};

struct Layout {
  std::string name;  // without '$'
  std::vector<Type> fields;
  std::string capacity;           // decimal spelling
  bool updatable = false;
  std::optional<std::string> entry;  // procedure name, without '@'
};

struct Frame {
  std::string name;  // without '!'
  std::vector<Type> saved;
  Type result = Type::I64;
  std::string target;  // procedure name, without '@'
};

enum class Form : std::uint8_t { Cfg, Ssa };

struct Module {
  std::string version = "1";
  std::string profile;  // raw JsonString token, quotes included
  Form form = Form::Cfg;
  std::vector<std::string> exports;   // callable names, without '@'
  std::vector<Layout> layouts;
  std::vector<Frame> frames;
  std::vector<Callable> callables;
};

// ---- simple graph helpers -------------------------------------------------

Callable* find_callable(Module& m, std::string_view name);
const Callable* find_callable(const Module& m, std::string_view name);

Block* find_block(Callable& c, std::string_view name);
const Block* find_block(const Callable& c, std::string_view name);

// Successors of a block according to its terminator (jump/branch; empty for
// return/tail/tail-entry/resume/fail).
std::vector<std::string_view> successors(const Block& b);

// Predecessors of a block within its callable.
std::vector<std::string_view> predecessors(const Callable& c, const Block& b);

}  // namespace stella_ir