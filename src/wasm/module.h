// The part of WebAssembly this compiler uses: a module as data, with a binary
// encoder and a printer for the text format.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace wc::wasm {

enum class ValueType : std::uint8_t { I32 = 0x7f, I64 = 0x7e, F64 = 0x7c };

// name, binary opcode (0xfcNN is the two-byte form), text, immediate kind
#define WC_WASM_OPS(X)                                                         \
  X(Unreachable, 0x00, "unreachable", None)                                    \
  X(Block, 0x02, "block", Opens)                                               \
  X(Loop, 0x03, "loop", Opens)                                                 \
  X(If, 0x04, "if", Opens)                                                     \
  X(Else, 0x05, "else", None)                                                  \
  X(End, 0x0b, "end", None)                                                    \
  X(Br, 0x0c, "br", Index)                                                     \
  X(BrIf, 0x0d, "br_if", Index)                                                \
  X(Return, 0x0f, "return", None)                                              \
  X(Call, 0x10, "call", Function)                                              \
  X(LocalGet, 0x20, "local.get", Index)                                        \
  X(LocalSet, 0x21, "local.set", Index)                                        \
  X(LocalTee, 0x22, "local.tee", Index)                                        \
  X(GlobalGet, 0x23, "global.get", Global)                                     \
  X(GlobalSet, 0x24, "global.set", Global)                                     \
  X(I32Load, 0x28, "i32.load", Memory4)                                        \
  X(I64Load, 0x29, "i64.load", Memory8)                                        \
  X(F64Load, 0x2b, "f64.load", Memory8)                                        \
  X(I32Store, 0x36, "i32.store", Memory4)                                      \
  X(I64Store, 0x37, "i64.store", Memory8)                                      \
  X(F64Store, 0x39, "f64.store", Memory8)                                      \
  X(MemorySize, 0x3f, "memory.size", Zero)                                     \
  X(MemoryGrow, 0x40, "memory.grow", Zero)                                     \
  X(I32Const, 0x41, "i32.const", I32)                                          \
  X(I64Const, 0x42, "i64.const", I64)                                          \
  X(F64Const, 0x44, "f64.const", F64)                                          \
  X(I32Eqz, 0x45, "i32.eqz", None)                                             \
  X(I32Eq, 0x46, "i32.eq", None)                                               \
  X(I32Ne, 0x47, "i32.ne", None)                                               \
  X(I32GtU, 0x4b, "i32.gt_u", None)                                            \
  X(I32GeU, 0x4f, "i32.ge_u", None)                                            \
  X(I64Eq, 0x51, "i64.eq", None)                                               \
  X(I64Ne, 0x52, "i64.ne", None)                                               \
  X(I64LtS, 0x53, "i64.lt_s", None)                                            \
  X(I64GtS, 0x55, "i64.gt_s", None)                                            \
  X(I64LeS, 0x57, "i64.le_s", None)                                            \
  X(I64GeS, 0x59, "i64.ge_s", None)                                            \
  X(I64GeU, 0x5a, "i64.ge_u", None)                                            \
  X(F64Eq, 0x61, "f64.eq", None)                                               \
  X(F64Ne, 0x62, "f64.ne", None)                                               \
  X(F64Lt, 0x63, "f64.lt", None)                                               \
  X(F64Gt, 0x64, "f64.gt", None)                                               \
  X(F64Le, 0x65, "f64.le", None)                                               \
  X(F64Ge, 0x66, "f64.ge", None)                                               \
  X(I32Add, 0x6a, "i32.add", None)                                             \
  X(I32Sub, 0x6b, "i32.sub", None)                                             \
  X(I32Mul, 0x6c, "i32.mul", None)                                             \
  X(I32And, 0x71, "i32.and", None)                                             \
  X(I32Or, 0x72, "i32.or", None)                                               \
  X(I32Shl, 0x74, "i32.shl", None)                                             \
  X(I32ShrU, 0x76, "i32.shr_u", None)                                          \
  X(I64Add, 0x7c, "i64.add", None)                                             \
  X(I64Sub, 0x7d, "i64.sub", None)                                             \
  X(I64Mul, 0x7e, "i64.mul", None)                                             \
  X(I64DivS, 0x7f, "i64.div_s", None)                                          \
  X(I64RemS, 0x81, "i64.rem_s", None)                                          \
  X(F64Neg, 0x9a, "f64.neg", None)                                             \
  X(F64Add, 0xa0, "f64.add", None)                                             \
  X(F64Sub, 0xa1, "f64.sub", None)                                             \
  X(F64Mul, 0xa2, "f64.mul", None)                                             \
  X(F64Div, 0xa3, "f64.div", None)                                             \
  X(I32WrapI64, 0xa7, "i32.wrap_i64", None)                                    \
  X(F64ConvertI64S, 0xb9, "f64.convert_i64_s", None)                           \
  X(I64TruncSatF64S, 0xfc06, "i64.trunc_sat_f64_s", None)                      \
  X(MemoryCopy, 0xfc0a, "memory.copy", TwoZeros)

enum class Op : std::uint16_t {
#define WC_WASM_ENUM(name, code, text, immediate) name = code,
  WC_WASM_OPS(WC_WASM_ENUM)
#undef WC_WASM_ENUM
};

struct Instr {
  Op op;
  std::int64_t value = 0; // Index or integer constant.
  double number = 0;      // f64.const.
};

struct FunctionType {
  std::vector<ValueType> params;
  std::vector<ValueType> results;
  bool operator==(const FunctionType &) const = default;
};

struct Import {
  std::string module;
  std::string name;
  std::uint32_t type;
};

struct Function {
  std::string name; // For the name section and the text format.
  std::uint32_t type = 0;
  std::vector<ValueType> locals; // After the parameters.
  std::vector<Instr> body;       // Without the final `end`.
};

// A mutable i32.
struct Global {
  std::string name;
  std::int32_t init = 0;
};

struct Export {
  std::string name;
  std::uint32_t function;
};

struct Module {
  std::vector<FunctionType> types;
  std::vector<Import> imports; // Functions; they are numbered first.
  std::vector<Function> functions;
  std::uint32_t memoryMin = 1, memoryMax = 1; // In 64 KiB pages.
  std::vector<Global> globals;
  std::vector<Export> exports;

  std::uint32_t typeIndex(const FunctionType &type);
};

// `names` adds the custom section that gives functions their names.
std::vector<std::uint8_t> encode(const Module &m, bool names = true);

std::string toText(const Module &m);

} // namespace wc::wasm
