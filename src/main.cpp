// stage2 MODE: reads one Stella IR module (SIR) from stdin, writes the result
// to stdout, diagnostics to stderr. Exit code 0 on success.
//
// Mode table (chosen SSA exit: CFG):
//   ssa             CFG       -> SSA
//   sccp, dce, cse  SSA       -> SSA
//   lower-cfg       SSA       -> CFG
//   pipeline-cfg    CFG       -> CFG
// The functional modes are out of scope for this project.

#include <iostream>
#include <string>
#include <string_view>

#include "stella_opt/cse.hpp"
#include "stella_opt/dce.hpp"
#include "stella_opt/ir.hpp"
#include "stella_opt/lower_cfg.hpp"
#include "stella_opt/sccp.hpp"
#include "stella_opt/sir.hpp"
#include "stella_opt/ssa.hpp"

namespace {

constexpr std::string_view kModes[] = {
    "ssa",
    "sccp",
    "dce",
    "cse",
    "lower-cfg",
    "pipeline-cfg",
};

bool is_known_mode(std::string_view mode) {
  for (std::string_view m : kModes)
    if (mode == m) return true;
  return false;
}

void usage(std::ostream& os) {
  os << "usage: stage2 MODE < input.sir > output.sir\n"
        "modes: ssa sccp dce cse lower-cfg pipeline-cfg\n";
}

stella_ir::Module read_module() {
  std::string text((std::istreambuf_iterator<char>(std::cin)),
                   std::istreambuf_iterator<char>());
  if (text.empty())
    throw stella_ir::ParseError{"empty input: expected a Stella IR module"};
  return stella_ir::parse_sir(text);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    usage(std::cerr);
    return 2;
  }
  const std::string mode = argv[1];
  if (mode == "lower-functional" || mode == "pipeline-functional") {
    std::cerr << "stage2: mode '" << mode << "' is not implemented: "
                 "the chosen SSA exit is CFG\n";
    return 1;
  }
  if (!is_known_mode(mode)) {
    usage(std::cerr);
    return 2;
  }

  stella_ir::Module mod;
  try {
    mod = read_module();
  } catch (const stella_ir::ParseError& e) {
    std::cerr << "stage2: " << e.message << "\n";
    return 1;
  }

  // Passes are applied here, mode by mode. Until implemented, every mode
  // is the identity transformation (a no-op), which keeps the pipeline
  // testable end to end.
  if (mode == "ssa") {
    if (mod.form == stella_ir::Form::Cfg) stella_ir::build_ssa(mod);
  } else if (mode == "sccp") {
    if (mod.form == stella_ir::Form::Ssa) stella_ir::run_sccp(mod);
  } else if (mode == "dce") {
    if (mod.form == stella_ir::Form::Ssa) stella_ir::run_dce(mod);
  } else if (mode == "cse") {
    if (mod.form == stella_ir::Form::Ssa) stella_ir::run_cse(mod);
  } else if (mode == "lower-cfg") {
    if (mod.form == stella_ir::Form::Ssa) stella_ir::lower_cfg(mod);
  } else if (mode == "pipeline-cfg") {
    if (mod.form == stella_ir::Form::Cfg) stella_ir::build_ssa(mod);
    if (mod.form == stella_ir::Form::Ssa) stella_ir::run_sccp(mod);
    if (mod.form == stella_ir::Form::Ssa) stella_ir::run_dce(mod);
    if (mod.form == stella_ir::Form::Ssa) stella_ir::run_cse(mod);
    if (mod.form == stella_ir::Form::Ssa) stella_ir::lower_cfg(mod);
  }

  std::cout << stella_ir::print_sir(mod);
  return 0;
}