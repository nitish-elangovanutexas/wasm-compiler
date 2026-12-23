// The binary format: https://webassembly.github.io/spec/core/binary/
#include <algorithm>
#include <bit>

#include "wasm/module.h"

namespace wc::wasm {
namespace {

enum class Immediate {
  None,
  Opens,
  Index,
  Function,
  Global,
  Memory4,
  Memory8,
  Zero,
  TwoZeros,
  I32,
  I64,
  F64,
};

Immediate immediateOf(Op op) {
  switch (op) {
#define WC_WASM_CASE(name, code, text, immediate)                              \
  case Op::name:                                                               \
    return Immediate::immediate;
    WC_WASM_OPS(WC_WASM_CASE)
#undef WC_WASM_CASE
  }
  return Immediate::None;
}

using Bytes = std::vector<std::uint8_t>;

void byte(Bytes &out, unsigned v) {
  out.push_back(static_cast<std::uint8_t>(v));
}

// LEB128, shortest form.
void unsignedInt(Bytes &out, std::uint64_t v) {
  do {
    unsigned low = v & 0x7f;
    v >>= 7;
    byte(out, v ? low | 0x80 : low);
  } while (v);
}

void signedInt(Bytes &out, std::int64_t v) {
  for (;;) {
    unsigned low = static_cast<unsigned>(v & 0x7f);
    v >>= 7; // Arithmetic.
    bool done = (v == 0 && !(low & 0x40)) || (v == -1 && (low & 0x40));
    byte(out, done ? low : low | 0x80);
    if (done)
      return;
  }
}

void text(Bytes &out, const std::string &s) {
  unsignedInt(out, s.size());
  out.insert(out.end(), s.begin(), s.end());
}

void section(Bytes &out, unsigned id, const Bytes &contents) {
  byte(out, id);
  unsignedInt(out, contents.size());
  out.insert(out.end(), contents.begin(), contents.end());
}

void instruction(Bytes &out, const Instr &i) {
  unsigned code = static_cast<unsigned>(i.op);
  if (code > 0xff) {
    byte(out, code >> 8);
    unsignedInt(out, code & 0xff);
  } else {
    byte(out, code);
  }
  switch (immediateOf(i.op)) {
  case Immediate::None:
    break;
  case Immediate::Opens:
    byte(out, 0x40); // No parameters or results.
    break;
  case Immediate::Index:
  case Immediate::Function:
  case Immediate::Global:
    unsignedInt(out, static_cast<std::uint64_t>(i.value));
    break;
  case Immediate::Memory4:
    unsignedInt(out, 2); // Alignment, as a power of two.
    unsignedInt(out, 0); // Offset.
    break;
  case Immediate::Memory8:
    unsignedInt(out, 3);
    unsignedInt(out, 0);
    break;
  case Immediate::Zero:
    byte(out, 0); // Memory 0.
    break;
  case Immediate::TwoZeros:
    byte(out, 0);
    byte(out, 0);
    break;
  case Immediate::I32:
    signedInt(out, static_cast<std::int32_t>(i.value));
    break;
  case Immediate::I64:
    signedInt(out, i.value);
    break;
  case Immediate::F64: {
    auto bits = std::bit_cast<std::uint64_t>(i.number);
    for (int k = 0; k < 8; ++k)
      byte(out, (bits >> (8 * k)) & 0xff);
    break;
  }
  }
}

} // namespace

std::uint32_t Module::typeIndex(const FunctionType &type) {
  auto it = std::find(types.begin(), types.end(), type);
  if (it == types.end())
    it = types.insert(types.end(), type);
  return static_cast<std::uint32_t>(it - types.begin());
}

std::vector<std::uint8_t> encode(const Module &m, bool names) {
  Bytes out = {0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00};
  Bytes s;

  unsignedInt(s, m.types.size());
  for (const FunctionType &t : m.types) {
    byte(s, 0x60);
    unsignedInt(s, t.params.size());
    for (ValueType v : t.params)
      byte(s, static_cast<unsigned>(v));
    unsignedInt(s, t.results.size());
    for (ValueType v : t.results)
      byte(s, static_cast<unsigned>(v));
  }
  section(out, 1, s);

  s.clear();
  unsignedInt(s, m.imports.size());
  for (const Import &i : m.imports) {
    text(s, i.module);
    text(s, i.name);
    byte(s, 0x00); // A function.
    unsignedInt(s, i.type);
  }
  section(out, 2, s);

  s.clear();
  unsignedInt(s, m.functions.size());
  for (const Function &f : m.functions)
    unsignedInt(s, f.type);
  section(out, 3, s);

  s.clear();
  unsignedInt(s, 1);
  byte(s, 0x01); // With a maximum.
  unsignedInt(s, m.memoryMin);
  unsignedInt(s, m.memoryMax);
  section(out, 5, s);

  s.clear();
  unsignedInt(s, m.globals.size());
  for (const Global &g : m.globals) {
    byte(s, static_cast<unsigned>(ValueType::I32));
    byte(s, 0x01); // Mutable.
    instruction(s, {Op::I32Const, g.init});
    instruction(s, {Op::End});
  }
  section(out, 6, s);

  s.clear();
  unsignedInt(s, m.exports.size());
  for (const Export &e : m.exports) {
    text(s, e.name);
    byte(s, 0x00);
    unsignedInt(s, e.function);
  }
  section(out, 7, s);

  s.clear();
  unsignedInt(s, m.functions.size());
  for (const Function &f : m.functions) {
    Bytes body;
    // Locals are declared as runs of one type.
    std::vector<std::pair<std::size_t, ValueType>> runs;
    for (ValueType v : f.locals) {
      if (runs.empty() || runs.back().second != v)
        runs.push_back({0, v});
      ++runs.back().first;
    }
    unsignedInt(body, runs.size());
    for (auto &[count, type] : runs) {
      unsignedInt(body, count);
      byte(body, static_cast<unsigned>(type));
    }
    for (const Instr &i : f.body)
      instruction(body, i);
    instruction(body, {Op::End});
    unsignedInt(s, body.size());
    s.insert(s.end(), body.begin(), body.end());
  }
  section(out, 10, s);

  if (names) {
    Bytes map;
    unsignedInt(map, m.imports.size() + m.functions.size());
    std::size_t index = 0;
    for (const Import &i : m.imports) {
      unsignedInt(map, index++);
      text(map, i.module + "." + i.name);
    }
    for (const Function &f : m.functions) {
      unsignedInt(map, index++);
      text(map, f.name);
    }
    s.clear();
    text(s, "name");
    section(s, 1, map); // Function names.
    section(out, 0, s);
  }
  return out;
}

} // namespace wc::wasm
