// The text format, in the flat instruction style. Assembling the output with
// wat2wasm gives the bytes encode(m, false) produces; a test checks that.
#include <bit>
#include <cmath>
#include <cstdio>

#include "wasm/module.h"

namespace wc::wasm {
namespace {

const char *name(ValueType t) {
  switch (t) {
  case ValueType::I32: return "i32";
  case ValueType::I64: return "i64";
  case ValueType::F64: return "f64";
  }
  return "?";
}

const char *mnemonic(Op op) {
  switch (op) {
#define WC_WASM_CASE(name, code, text, immediate)                              \
  case Op::name:                                                               \
    return text;
    WC_WASM_OPS(WC_WASM_CASE)
#undef WC_WASM_CASE
  }
  return "?";
}

// Hexadecimal, so that every bit survives.
std::string number(double v) {
  char buf[64];
  auto bits = std::bit_cast<std::uint64_t>(v);
  const char *sign = bits >> 63 ? "-" : "";
  if (std::isnan(v))
    std::snprintf(buf, sizeof buf, "%snan:0x%llx", sign,
                  static_cast<unsigned long long>(bits & 0xfffffffffffffULL));
  else if (std::isinf(v))
    std::snprintf(buf, sizeof buf, "%sinf", sign);
  else
    std::snprintf(buf, sizeof buf, "%a", v);
  return buf;
}

std::string signature(const FunctionType &t) {
  std::string out;
  if (!t.params.empty()) {
    out += " (param";
    for (ValueType v : t.params)
      out += std::string(" ") + name(v);
    out += ")";
  }
  if (!t.results.empty()) {
    out += " (result";
    for (ValueType v : t.results)
      out += std::string(" ") + name(v);
    out += ")";
  }
  return out;
}

} // namespace

std::string toText(const Module &m) {
  std::vector<std::string> functionNames;
  for (const Import &i : m.imports)
    functionNames.push_back("$" + i.module + "." + i.name);
  for (const Function &f : m.functions)
    functionNames.push_back("$" + f.name);

  std::string out = "(module\n";
  for (std::size_t i = 0; i < m.types.size(); ++i)
    out += "  (type (;" + std::to_string(i) + ";) (func" +
           signature(m.types[i]) + "))\n";
  for (std::size_t i = 0; i < m.imports.size(); ++i)
    out += "  (import \"" + m.imports[i].module + "\" \"" + m.imports[i].name +
           "\" (func " + functionNames[i] + " (type " +
           std::to_string(m.imports[i].type) + ")))\n";

  for (std::size_t k = 0; k < m.functions.size(); ++k) {
    const Function &f = m.functions[k];
    out += "  (func $" + f.name + " (type " + std::to_string(f.type) + ")" +
           signature(m.types[f.type]) + "\n";
    if (!f.locals.empty()) {
      out += "    (local";
      for (ValueType v : f.locals)
        out += std::string(" ") + name(v);
      out += ")\n";
    }
    std::size_t depth = 2;
    for (const Instr &i : f.body) {
      if (i.op == Op::End || i.op == Op::Else)
        --depth;
      // Very deep nesting stops indenting rather than filling lines.
      out += std::string(2 * std::min<std::size_t>(depth, 24), ' ') +
             mnemonic(i.op);
      switch (i.op) {
      case Op::Br:
      case Op::BrIf:
      case Op::LocalGet:
      case Op::LocalSet:
      case Op::LocalTee:
      case Op::I64Const:
        out += " " + std::to_string(i.value);
        break;
      case Op::I32Const:
        out += " " + std::to_string(static_cast<std::int32_t>(i.value));
        break;
      case Op::F64Const:
        out += " " + number(i.number);
        break;
      case Op::Call:
        out += " " + functionNames[static_cast<std::size_t>(i.value)];
        break;
      case Op::GlobalGet:
      case Op::GlobalSet:
        out += " $" + m.globals[static_cast<std::size_t>(i.value)].name;
        break;
      default:
        break;
      }
      out += '\n';
      if (i.op == Op::Block || i.op == Op::Loop || i.op == Op::If ||
          i.op == Op::Else)
        ++depth;
    }
    out += "  )\n";
  }

  out += "  (memory " + std::to_string(m.memoryMin) + " " +
         std::to_string(m.memoryMax) + ")\n";
  for (const Global &g : m.globals)
    out += "  (global $" + g.name + " (mut i32) (i32.const " +
           std::to_string(g.init) + "))\n";
  for (const Export &e : m.exports)
    out += "  (export \"" + e.name + "\" (func " + functionNames[e.function] +
           "))\n";
  return out + ")\n";
}

} // namespace wc::wasm
