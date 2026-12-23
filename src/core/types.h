// Semantic types. Types are interned, so type equality is pointer equality.
#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace wc {

// Error marks an expression whose type could not be determined; it silences
// follow-on diagnostics.
enum class TypeKind : std::uint8_t { Error, Void, Int, Float, Bool, Array, Struct };

struct Type {
  TypeKind kind;
  std::string name;              // As written in source: "[int; 4]".
  std::uint64_t words = 0;       // Size in 8-byte words.
  std::uint32_t depth = 1;       // Nesting of arrays and structs.
  const Type *element = nullptr; // Array.
  std::uint32_t length = 0;      // Array.
  std::uint32_t structIndex = 0; // Struct.

  bool isAggregate() const {
    return kind == TypeKind::Array || kind == TypeKind::Struct;
  }
  bool isScalar() const {
    return kind == TypeKind::Int || kind == TypeKind::Float ||
           kind == TypeKind::Bool;
  }
};

struct StructField {
  std::string name;
  const Type *type;
};

struct StructInfo {
  std::string name;
  std::vector<StructField> fields;
  Type *type;

  // -1 if there is no such field.
  int fieldIndex(const std::string &field) const {
    for (std::size_t i = 0; i < fields.size(); ++i)
      if (fields[i].name == field)
        return static_cast<int>(i);
    return -1;
  }
};

class TypeContext {
public:
  TypeContext() = default;
  TypeContext(const TypeContext &) = delete;
  TypeContext &operator=(const TypeContext &) = delete;

  const Type *errorType() const { return &error_; }
  const Type *voidType() const { return &void_; }
  const Type *intType() const { return &int_; }
  const Type *floatType() const { return &float_; }
  const Type *boolType() const { return &bool_; }

  const Type *array(const Type *element, std::uint32_t length) {
    auto &slot = arrays_[{element, length}];
    if (!slot) {
      Type t{TypeKind::Array,
             "[" + element->name + "; " + std::to_string(length) + "]"};
      t.words = element->words * length;
      t.depth = element->depth + 1;
      t.element = element;
      t.length = length;
      storage_.push_back(std::move(t));
      slot = &storage_.back();
    }
    return slot;
  }

  // Creates a struct with no fields yet; the checker fills them in.
  std::uint32_t declareStruct(const std::string &name) {
    Type t{TypeKind::Struct, name};
    t.structIndex = static_cast<std::uint32_t>(structs_.size());
    storage_.push_back(std::move(t));
    structs_.push_back({name, {}, &storage_.back()});
    return storage_.back().structIndex;
  }

  StructInfo &structAt(std::uint32_t index) { return structs_[index]; }
  const StructInfo &structAt(std::uint32_t index) const {
    return structs_[index];
  }
  std::size_t structCount() const { return structs_.size(); }

private:
  Type error_{TypeKind::Error, "<error>", 1};
  Type void_{TypeKind::Void, "void", 0};
  Type int_{TypeKind::Int, "int", 1};
  Type float_{TypeKind::Float, "float", 1};
  Type bool_{TypeKind::Bool, "bool", 1};
  std::deque<Type> storage_; // Stable addresses.
  std::map<std::pair<const Type *, std::uint32_t>, const Type *> arrays_;
  std::vector<StructInfo> structs_;
};

} // namespace wc
