// SIR (Stella IR text format) parsing and printing.
//
// The implemented grammar is a direct transcription of grammar/StellaIR.cf
// from the starter kit, restricted to the cfg and ssa forms (the functional
// form is not a project output). The parser is hand-written (the kit's
// bison/flex generators are not available) and zero-dependency.
#pragma once

#include <string>

#include "stella_opt/ir.hpp"

namespace stella_ir {

struct ParseError {
  std::string message;
};

// Parses one SIR module. Throws ParseError on syntax errors; a module in the
// functional form is rejected with a clear message.
Module parse_sir(const std::string& text);

// Prints the module in SIR. The output is verified with ./stella ir-check.
std::string print_sir(const Module& m);

}  // namespace stella_ir