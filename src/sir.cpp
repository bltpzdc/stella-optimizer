// SIR (Stella IR text format): hand-written lexer, parser and printer.
//
// The syntax follows grammar/StellaIR.cf from the starter kit (LBNF notation),
// restricted to the graph forms cfg and ssa. JsonString tokens and Decimal
// tokens keep their original spelling, so the printer reproduces them
// verbatim; in particular, runtime attributes are opaque for the optimizer.

#include "stella_opt/sir.hpp"

#include <cctype>
#include <cstring>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace stella_ir {

namespace {

// ---------------------------------------------------------------- lexer ---

enum class TokKind : std::uint8_t {
  Sigil,    // %x, @f, $L, !K, ^b (text includes the sigil)
  Decimal,  // 0 | -?[1-9][0-9]*
  Json,     // JSON string token, quotes and escapes preserved
  Word,     // [A-Za-z_][A-Za-z0-9_]* or the fixed keywords "stella-ir"/"tail-entry"
  Arrow,    // ->
  LParen, RParen, LBracket, RBracket, LBrace, RBrace, Comma, Semi, Colon, Equal,
  End,
};

struct Token {
  TokKind kind = TokKind::End;
  std::string text;
  int line = 1;
  int col = 1;
};

struct Lexer {
  const char* p;
  const char* end;
  int line = 1;
  int col = 1;

  explicit Lexer(const std::string& s) : p(s.data()), end(s.data() + s.size()) {}

  [[noreturn]] void error(std::string msg) const {
    throw ParseError{"line " + std::to_string(line) + ": " + std::move(msg)};
  }

  void advance() {
    ++p;
    ++col;
  }

  bool at_end() const { return p >= end; }

  Token next() {
    for (;;) {
      while (!at_end() && (*p == ' ' || *p == '\t' || *p == '\r')) advance();
      if (!at_end() && *p == '\n') {
        advance();
        ++line;
        col = 1;
        continue;
      }
      if (!at_end() && *p == '/' && p + 1 < end && p[1] == '/') {
        while (!at_end() && *p != '\n') advance();
        continue;
      }
      break;
    }

    Token t;
    t.line = line;
    t.col = col;
    if (at_end()) {
      t.kind = TokKind::End;
      return t;
    }

    const char c = *p;
    if (std::strchr("%@$!^", c) != nullptr) {
      advance();
      if (at_end() || !(std::isalpha(static_cast<unsigned char>(*p)) || *p == '_'))
        error("expected a name after '" + std::string(1, c) + "'");
      t.kind = TokKind::Sigil;
      t.text = c;
      while (!at_end() && (std::isalnum(static_cast<unsigned char>(*p)) || *p == '_')) {
        t.text += *p;
        advance();
      }
      return t;
    }

    if (std::isdigit(static_cast<unsigned char>(c))) {
      t.kind = TokKind::Decimal;
      if (c == '0') {
        t.text = "0";
        advance();
      } else {
        while (!at_end() && std::isdigit(static_cast<unsigned char>(*p))) {
          t.text += *p;
          advance();
        }
      }
      return t;
    }

    if (c == '-') {
      if (p + 1 < end && p[1] == '>') {
        advance();
        advance();
        t.kind = TokKind::Arrow;
        t.text = "->";
        return t;
      }
      if (p + 1 < end && std::isdigit(static_cast<unsigned char>(p[1])) && p[1] != '0') {
        advance();
        t.kind = TokKind::Decimal;
        t.text = "-";
        while (!at_end() && std::isdigit(static_cast<unsigned char>(*p))) {
          t.text += *p;
          advance();
        }
        return t;
      }
      error("unexpected '-'");
    }

    if (c == '"') {
      t.kind = TokKind::Json;
      t.text += c;
      advance();
      for (;;) {
        if (at_end()) error("unterminated string");
        const char d = *p;
        if (d == '"') {
          t.text += d;
          advance();
          break;
        }
        if (d == '\\') {
          t.text += d;
          advance();
          if (at_end()) error("unterminated escape");
          const char e = *p;
          if (std::strchr("\"\\/bfnrt", e) != nullptr) {
            t.text += e;
            advance();
          } else if (e == 'u') {
            t.text += e;
            advance();
            for (int i = 0; i < 4; ++i) {
              if (at_end() ||
                  !std::isxdigit(static_cast<unsigned char>(*p)))
                error("invalid \\u escape");
              t.text += *p;
              advance();
            }
          } else {
            error("invalid escape in string");
          }
          continue;
        }
        if (d == '\n' || d == '\r') error("newline in string");
        t.text += d;
        advance();
      }
      return t;
    }

    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
      t.kind = TokKind::Word;
      while (!at_end() && (std::isalnum(static_cast<unsigned char>(*p)) || *p == '_')) {
        t.text += *p;
        advance();
      }
      // Only two fixed keywords contain a hyphen in this grammar.
      if (!at_end() && *p == '-' && (t.text == "stella" || t.text == "tail")) {
        const std::string rest{p, end};  // begins with '-'
        if (t.text == "stella" && rest.rfind("-ir", 0) == 0)
          t.text = "stella-ir";
        else if (t.text == "tail" && rest.rfind("-entry", 0) == 0)
          t.text = "tail-entry";
        else
          error("unknown keyword '" + t.text + "-'");
        while (!at_end() && (std::isalnum(static_cast<unsigned char>(*p)) || *p == '_' || *p == '-')) {
          advance();
        }
      }
      return t;
    }

    const char* names = "()[]{},;:=";
    const char* where = std::strchr(names, c);
    if (where != nullptr) {
      advance();
      t.text = c;
      switch (c) {
        case '(': t.kind = TokKind::LParen; break;
        case ')': t.kind = TokKind::RParen; break;
        case '[': t.kind = TokKind::LBracket; break;
        case ']': t.kind = TokKind::RBracket; break;
        case '{': t.kind = TokKind::LBrace; break;
        case '}': t.kind = TokKind::RBrace; break;
        case ',': t.kind = TokKind::Comma; break;
        case ';': t.kind = TokKind::Semi; break;
        case ':': t.kind = TokKind::Colon; break;
        case '=': t.kind = TokKind::Equal; break;
        default: break;
      }
      return t;
    }

    error("unexpected character '" + std::string(1, c) + "'");
  }
};

// --------------------------------------------------------------- parser ---

struct Parser {
  std::vector<Token> toks;
  size_t pos = 0;

  explicit Parser(const std::string& s) {
    Lexer lx(s);
    for (;;) {
      Token t = lx.next();
      bool last = t.kind == TokKind::End;
      toks.push_back(std::move(t));
      if (last) break;
    }
  }

  [[noreturn]] void error(std::string msg) const {
    const Token& t = toks[pos];
    throw ParseError{"line " + std::to_string(t.line) + ": " + std::move(msg)};
  }

  const Token& peek() const { return toks[pos]; }

  const Token& take() {
    const Token& t = toks[pos];
    if (t.kind != TokKind::End) ++pos;
    return t;
  }

  bool is_word(std::string_view w) const {
    return peek().kind == TokKind::Word && peek().text == w;
  }

  Token expect(TokKind k, std::string_view what) {
    const Token& t = peek();
    if (t.kind != k) error("expected " + std::string(what) + ", got '" + (t.text.empty() ? "<eof>" : t.text) + "'");
    return take();
  }

  Token expect_sigil(char sigil, std::string_view what) {
    Token t = expect(TokKind::Sigil, what);
    if (t.text[0] != sigil)
      error("expected " + std::string(what) + " (" + std::string(1, sigil) + "), got '" + t.text + "'");
    return t;
  }

  void expect_word(std::string_view w) {
    if (!is_word(w))
      error("expected '" + std::string(w) + "', got '" + (peek().text.empty() ? "<eof>" : peek().text) + "'");
    take();
  }

  std::string name_of(const Token& t) { return t.text.substr(1); }

  // -------- production helpers --------

  Type read_type() {
    Token t = expect(TokKind::Word, "type");
    auto ty = stella_ir::parse_type(t.text);
    if (!ty) error("unknown type '" + t.text + "'");
    return *ty;
  }

  Binding parse_binding() {
    Token n = expect_sigil('%', "value name");
    expect(TokKind::Colon, "':'");
    return Binding{name_of(n), read_type()};
  }

  // "(" [ Binding ("," Binding)* ] ")"
  std::vector<Binding> parse_bindings() {
    expect(TokKind::LParen, "'('");
    std::vector<Binding> out;
    if (peek().kind != TokKind::RParen) {
      out.push_back(parse_binding());
      while (peek().kind == TokKind::Comma) {
        take();
        out.push_back(parse_binding());
      }
    }
    expect(TokKind::RParen, "')'");
    return out;
  }

  // "(" [ Type ("," Type)* ] ")"
  std::vector<Type> parse_types() {
    expect(TokKind::LParen, "'('");
    std::vector<Type> out;
    if (peek().kind != TokKind::RParen) {
      out.push_back(read_type());
      while (peek().kind == TokKind::Comma) {
        take();
        out.push_back(read_type());
      }
    }
    expect(TokKind::RParen, "')'");
    return out;
  }

  Operand parse_atom() {
    const Token& t = peek();
    switch (t.kind) {
      case TokKind::Sigil: {
        if (t.text[0] != '%') error("expected a value name (%), got '" + t.text + "'");
        take();
        return Operand{Operand::Kind::Var, name_of(t), {}, false};
      }
      case TokKind::Decimal:
        take();
        return Operand{Operand::Kind::I64, {}, t.text, false};
      case TokKind::Word:
        if (t.text == "true" || t.text == "false") {
          take();
          return Operand{Operand::Kind::Bool, {}, {}, t.text == "true"};
        }
        error("expected an operand, got '" + t.text + "'");
      default:
        error("expected an operand");
    }
  }

  // "(" [ Atom ("," Atom)* ] ")"
  std::vector<Operand> parse_args() {
    expect(TokKind::LParen, "'('");
    std::vector<Operand> out;
    if (peek().kind != TokKind::RParen) {
      out.push_back(parse_atom());
      while (peek().kind == TokKind::Comma) {
        take();
        out.push_back(parse_atom());
      }
    }
    expect(TokKind::RParen, "')'");
    return out;
  }

  Static parse_static() {
    const Token& t = peek();
    if (t.kind == TokKind::Json) {
      take();
      return Static{Static::Kind::Str, t.text, false, {}, {}};
    }
    if (t.kind == TokKind::Word && (t.text == "true" || t.text == "false")) {
      take();
      return Static{Static::Kind::Bool, {}, t.text == "true", {}, {}};
    }
    if (t.kind == TokKind::LBrace) return parse_attributes();
    if (t.kind == TokKind::LBracket) {
      take();
      Static s{Static::Kind::Arr, {}, false, {}, {}};
      if (peek().kind != TokKind::RBracket) {
        s.arr.push_back(parse_static());
        while (peek().kind == TokKind::Comma) {
          take();
          s.arr.push_back(parse_static());
        }
      }
      expect(TokKind::RBracket, "']'");
      return s;
    }
    error("expected a static value");
  }

  // "{" [ Attribute ("," Attribute)* ] "}"   Attribute: JsonString ":" StaticValue
  Static parse_attributes() {
    expect(TokKind::LBrace, "'{'");
    Static s{Static::Kind::Obj, {}, false, {}, {}};
    if (peek().kind != TokKind::RBrace) {
      for (;;) {
        Token k = expect(TokKind::Json, "attribute key");
        expect(TokKind::Colon, "':'");
        Static v = parse_static();
        s.obj.emplace_back(k.text, std::move(v));
        if (peek().kind != TokKind::Comma) break;
        take();
      }
    }
    expect(TokKind::RBrace, "'}'");
    return s;
  }

  bool is_scalar_word(std::string_view w) {
    static const char* kScalarOps[] = {
        "copy", "add", "sub", "mul", "div", "rem",
        "eq", "ne", "lt", "le", "gt", "ge",
        "not", "and", "or", "xor"};
    for (const char* op : kScalarOps)
      if (w == op) return true;
    return false;
  }

  Instruction parse_instruction() {
    // "[" [ Binding ("," Binding)* ] "]" "=" Rhs ";"
    expect(TokKind::LBracket, "'['");
    std::vector<Binding> results;
    if (peek().kind != TokKind::RBracket) {
      results.push_back(parse_binding());
      while (peek().kind == TokKind::Comma) {
        take();
        results.push_back(parse_binding());
      }
    }
    expect(TokKind::RBracket, "']'");
    expect(TokKind::Equal, "'='");

    Token rh = expect(TokKind::Word, "instruction name");
    Instruction ins;
    if (is_scalar_word(rh.text)) {
      ins.op = scalar_op(rh.text);
      ins.args = parse_args();
    } else if (rh.text == "call") {
      ins.op = Op::Call;
      Token c = expect_sigil('@', "callee");
      ins.target = name_of(c);
      ins.args = parse_args();
    } else if (rh.text == "run") {
      ins.op = Op::Run;
      Token c = expect_sigil('@', "target");
      ins.target = name_of(c);
      ins.args = parse_args();
    } else if (rh.text == "runtime") {
      ins.op = Op::Runtime;
      Token n = expect(TokKind::Json, "runtime operation name");
      ins.name = n.text;
      ins.args = parse_args();
      ins.attributes = parse_attributes();
    } else {
      error("unknown instruction '" + rh.text + "'");
    }
    ins.results = std::move(results);
    expect(TokKind::Semi, "';'");
    return ins;
  }

  static Op scalar_op(std::string_view w) {
    if (w == "copy") return Op::Copy;
    if (w == "add") return Op::Add;
    if (w == "sub") return Op::Sub;
    if (w == "mul") return Op::Mul;
    if (w == "div") return Op::Div;
    if (w == "rem") return Op::Rem;
    if (w == "eq") return Op::Eq;
    if (w == "ne") return Op::Ne;
    if (w == "lt") return Op::Lt;
    if (w == "le") return Op::Le;
    if (w == "gt") return Op::Gt;
    if (w == "ge") return Op::Ge;
    if (w == "not") return Op::Not;
    if (w == "and") return Op::And;
    if (w == "or") return Op::Or;
    if (w == "xor") return Op::Xor;
    return Op::Copy;  // unreachable
  }

  Phi parse_phi() {
    // "%x: i64 = phi {" [ Incoming ("," Incoming)* ] "};"
    Binding b = parse_binding();
    expect(TokKind::Equal, "'='");
    expect_word("phi");
    expect(TokKind::LBrace, "'{'");
    Phi phi{b, {}};
    if (peek().kind != TokKind::RBrace) {
      for (;;) {
        Token pred = expect_sigil('^', "predecessor block");
        expect(TokKind::Colon, "':'");
        Operand v = parse_atom();
        phi.incoming.push_back(Incoming{name_of(pred), std::move(v)});
        if (peek().kind != TokKind::Comma) break;
        take();
      }
    }
    expect(TokKind::RBrace, "'}'");
    expect(TokKind::Semi, "';'");
    return phi;
  }

  Terminator parse_terminator() {
    Token w = expect(TokKind::Word, "terminator");
    Terminator t;
    if (w.text == "jump") {
      t.kind = TermKind::Jump;
      Token d = expect_sigil('^', "target block");
      t.target = name_of(d);
    } else if (w.text == "branch") {
      t.kind = TermKind::Branch;
      t.args.push_back(parse_atom());
      expect(TokKind::Comma, "','");
      Token a = expect_sigil('^', "then block");
      t.then = name_of(a);
      expect(TokKind::Comma, "','");
      Token b = expect_sigil('^', "else block");
      t.els = name_of(b);
    } else if (w.text == "return") {
      t.kind = TermKind::Return;
      t.args.push_back(parse_atom());
    } else if (w.text == "tail") {
      t.kind = TermKind::Tail;
      Token c = expect_sigil('@', "target procedure");
      t.target = name_of(c);
      t.args = parse_args();
    } else if (w.text == "tail-entry") {
      t.kind = TermKind::TailEntry;
      t.signature = parse_types();
      t.args = parse_args();
    } else if (w.text == "resume") {
      t.kind = TermKind::Resume;
      t.args.push_back(parse_atom());
    } else if (w.text == "fail") {
      t.kind = TermKind::Fail;
      Token e = expect(TokKind::Json, "error code");
      t.error = e.text;
    } else {
      error("unknown terminator '" + w.text + "'");
    }
    expect(TokKind::Semi, "';'");
    return t;
  }

  Block parse_block() {
    Token d = expect_sigil('^', "block name");
    expect(TokKind::Colon, "':'");
    Block b;
    b.name = name_of(d);
    for (;;) {
      const Token& t = peek();
      if (t.kind == TokKind::Sigil && !t.text.empty() && t.text[0] == '%') {
        b.phis.push_back(parse_phi());
      } else if (t.kind == TokKind::LBracket) {
        b.instructions.push_back(parse_instruction());
      } else if (t.kind == TokKind::Word) {
        b.terminator = parse_terminator();
        break;
      } else {
        error("expected an instruction, phi or terminator");
      }
    }
    return b;
  }

  Callable parse_callable() {
    bool is_function = is_word("function");
    if (!is_function && !is_word("routine"))
      error("expected 'function' or 'routine'");
    take();
    Token n = expect_sigil('@', "callable name");
    Callable c;
    c.kind = is_function ? Kind::Function : Kind::Routine;
    c.name = name_of(n);
    c.params = parse_bindings();
    if (is_function) {
      expect(TokKind::Arrow, "'->'");
      c.result = read_type();
    }
    expect(TokKind::LBrace, "'{'");

    // Graph body: [ "locals" Parameters ";" ] "entry" Destination ";" Block*
    if (is_word("locals")) {
      take();
      c.locals = parse_bindings();
      expect(TokKind::Semi, "';'");
    }
    if (!is_word("entry"))
      error("expected 'entry' (or 'locals'); the functional body is not supported (chosen SSA exit: CFG)");
    take();
    Token e = expect_sigil('^', "entry block");
    c.entry = name_of(e);
    expect(TokKind::Semi, "';'");
    while (peek().kind == TokKind::Sigil && peek().text[0] == '^') {
      c.blocks.push_back(parse_block());
    }
    expect(TokKind::RBrace, "'}'");
    return c;
  }

  Layout parse_layout() {
    expect_word("layout");
    Token n = expect_sigil('$', "layout name");
    expect_word("fields");
    Layout l;
    l.name = name_of(n);
    l.fields = parse_types();
    expect_word("capacity");
    Token cap = expect(TokKind::Decimal, "capacity");
    l.capacity = cap.text;
    expect_word("updatable");
    Token up = expect(TokKind::Word, "true or false");
    if (up.text == "true") l.updatable = true;
    else if (up.text == "false") l.updatable = false;
    else error("expected true or false");
    expect_word("entry");
    if (is_word("none")) {
      take();
    } else {
      Token e = expect_sigil('@', "entry procedure");
      l.entry = name_of(e);
    }
    expect(TokKind::Semi, "';'");
    return l;
  }

  Frame parse_frame() {
    expect_word("frame");
    Token n = expect_sigil('!', "frame name");
    expect_word("saved");
    Frame f;
    f.name = name_of(n);
    f.saved = parse_types();
    expect_word("result");
    f.result = read_type();
    expect_word("target");
    Token t = expect_sigil('@', "target procedure");
    f.target = name_of(t);
    expect(TokKind::Semi, "';'");
    return f;
  }

  Module parse() {
    expect_word("stella-ir");
    Token ver = expect(TokKind::Decimal, "format version");
    Token form = expect(TokKind::Word, "form");
    Token profile = expect(TokKind::Json, "profile");
    expect(TokKind::Semi, "';'");

    Module m;
    m.version = ver.text;
    m.profile = profile.text;
    if (form.text == "cfg") m.form = Form::Cfg;
    else if (form.text == "ssa") m.form = Form::Ssa;
    else if (form.text == "functional")
      throw ParseError{"functional form is not supported (chosen SSA exit: CFG)"};
    else
      error("unknown form '" + form.text + "'");

    while (peek().kind != TokKind::End) {
      const Token& t = peek();
      if (is_word("export")) {
        take();
        for (;;) {
          Token e = expect_sigil('@', "exported callable");
          m.exports.push_back(name_of(e));
          if (peek().kind != TokKind::Comma) break;
          take();
        }
        expect(TokKind::Semi, "';'");
      } else if (is_word("layout")) {
        m.layouts.push_back(parse_layout());
      } else if (is_word("frame")) {
        m.frames.push_back(parse_frame());
      } else if (is_word("function") || is_word("routine")) {
        m.callables.push_back(parse_callable());
      } else {
        error("expected a declaration, got '" + t.text + "'");
      }
    }
    return m;
  }
};

// -------------------------------------------------------------- printer ---

std::string operand_text(const Operand& o) {
  switch (o.kind) {
    case Operand::Kind::Var: return "%" + o.name;
    case Operand::Kind::I64: return o.i64;
    case Operand::Kind::Bool: return o.boolean ? "true" : "false";
  }
  return "?";
}

std::string static_text(const Static& s) {
  std::string out;
  switch (s.kind) {
    case Static::Kind::Str:
      return s.raw;
    case Static::Kind::Bool:
      return s.boolean ? "true" : "false";
    case Static::Kind::Arr: {
      out = "[";
      for (size_t i = 0; i < s.arr.size(); ++i) {
        if (i) out += ",";
        out += static_text(s.arr[i]);
      }
      out += "]";
      return out;
    }
    case Static::Kind::Obj: {
      out = "{";
      for (size_t i = 0; i < s.obj.size(); ++i) {
        if (i) out += ",";
        out += s.obj[i].first + ":" + static_text(s.obj[i].second);
      }
      out += "}";
      return out;
    }
  }
  return out;
}

std::string type_name(Type t) { return std::string(to_string(t)); }

std::string binding_text(const Binding& b) {
  return "%" + b.name + ": " + type_name(b.type);
}

std::string bindings_text(const std::vector<Binding>& bs) {
  std::string out = "(";
  for (size_t i = 0; i < bs.size(); ++i) {
    if (i) out += ", ";
    out += binding_text(bs[i]);
  }
  out += ")";
  return out;
}

std::string types_text(const std::vector<Type>& ts) {
  std::string out = "(";
  for (size_t i = 0; i < ts.size(); ++i) {
    if (i) out += ", ";
    out += type_name(ts[i]);
  }
  out += ")";
  return out;
}

std::string args_text(const std::vector<Operand>& args) {
  std::string out = "(";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i) out += ", ";
    out += operand_text(args[i]);
  }
  out += ")";
  return out;
}

std::string results_text(const std::vector<Binding>& results) {
  std::string out = "[";
  for (size_t i = 0; i < results.size(); ++i) {
    if (i) out += ", ";
    out += binding_text(results[i]);
  }
  out += "]";
  return out;
}

const char* scalar_op_name(Op op) {
  switch (op) {
    case Op::Copy: return "copy";
    case Op::Add: return "add";
    case Op::Sub: return "sub";
    case Op::Mul: return "mul";
    case Op::Div: return "div";
    case Op::Rem: return "rem";
    case Op::Eq: return "eq";
    case Op::Ne: return "ne";
    case Op::Lt: return "lt";
    case Op::Le: return "le";
    case Op::Gt: return "gt";
    case Op::Ge: return "ge";
    case Op::Not: return "not";
    case Op::And: return "and";
    case Op::Or: return "or";
    case Op::Xor: return "xor";
    default: return "?";
  }
}

std::string instruction_text(const Instruction& ins) {
  std::string out;
  switch (ins.op) {
    case Op::Call:
      out = "call @" + ins.target + args_text(ins.args);
      break;
    case Op::Run:
      out = "run @" + ins.target + args_text(ins.args);
      break;
    case Op::Runtime:
      out = "runtime " + ins.name + args_text(ins.args) + " " + static_text(ins.attributes);
      break;
    default:
      out = scalar_op_name(ins.op) + args_text(ins.args);
      break;
  }
  return results_text(ins.results) + " = " + out + ";";
}

std::string phi_text(const Phi& phi) {
  std::string out = binding_text(phi.result) + " = phi {";
  for (size_t i = 0; i < phi.incoming.size(); ++i) {
    if (i) out += ", ";
    out += "^" + phi.incoming[i].pred + ": " + operand_text(phi.incoming[i].value);
  }
  out += "};";
  return out;
}

std::string terminator_text(const Terminator& t) {
  switch (t.kind) {
    case TermKind::Jump: return "jump ^" + t.target + ";";
    case TermKind::Branch: return "branch " + operand_text(t.args.at(0)) + ", ^" + t.then + ", ^" + t.els + ";";
    case TermKind::Return: return "return " + operand_text(t.args.at(0)) + ";";
    case TermKind::Tail: return "tail @" + t.target + args_text(t.args) + ";";
    case TermKind::TailEntry: return "tail-entry " + types_text(t.signature) + args_text(t.args) + ";";
    case TermKind::Resume: return "resume " + operand_text(t.args.at(0)) + ";";
    case TermKind::Fail: return "fail " + t.error + ";";
  }
  return "?;";
}

std::string body_text(const Callable& c, Form form) {
  std::string out;
  if (form == Form::Cfg) {
    out += "  locals " + bindings_text(c.locals) + ";\n";
  }
  out += "  entry ^" + c.entry + ";\n";
  for (const auto& b : c.blocks) {
    out += "\n";
    out += "  ^" + b.name + ":\n";
    for (const auto& p : b.phis) out += "    " + phi_text(p) + "\n";
    for (const auto& i : b.instructions) out += "    " + instruction_text(i) + "\n";
    out += "    " + terminator_text(b.terminator) + "\n";
  }
  return out;
}

}  // namespace

// ============================================================ public API ==

Module parse_sir(const std::string& text) { return Parser(text).parse(); }

std::string print_sir(const Module& m) {
  std::string out;
  out += "stella-ir " + m.version + " " + std::string(m.form == Form::Cfg ? "cfg" : "ssa") + " " + m.profile + ";\n";

  if (!m.exports.empty()) {
    out += "export ";
    for (size_t i = 0; i < m.exports.size(); ++i) {
      if (i) out += ", ";
      out += "@" + m.exports[i];
    }
    out += ";\n";
  }
  for (const auto& l : m.layouts) {
    out += "layout $" + l.name + " fields " + types_text(l.fields) + " capacity " + l.capacity +
           " updatable " + (l.updatable ? "true" : "false") + " entry " +
           (l.entry ? "@" + *l.entry : "none") + ";\n";
  }
  for (const auto& f : m.frames) {
    out += "frame !" + f.name + " saved " + types_text(f.saved) + " result " + type_name(f.result) +
           " target @" + f.target + ";\n";
  }
  for (const auto& c : m.callables) {
    out += "\n";
    if (c.kind == Kind::Function)
      out += "function @" + c.name + bindings_text(c.params) + " -> " + type_name(c.result) + " {\n";
    else
      out += "routine @" + c.name + bindings_text(c.params) + " {\n";
    out += body_text(c, m.form);
    out += "}\n";
  }
  return out;
}

}  // namespace stella_ir