// The generated LLVM IR contains no undefined behaviour: arithmetic has no
// nsw/nuw flags, division is guarded, element addresses are computed after the
// bounds check, float-to-int uses the saturating intrinsic, and no fast-math
// flags or fp contraction are allowed. So LLVM's own optimisations are safe.
#include "llvm/backend.h"

#include <mutex>
#include <unordered_map>

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>

#include "runtime/shared.h"

namespace wc {
namespace {

using ir::Instr;
using ir::Opcode;

// Builds one LLVM module from one IR module.
class ModuleEmitter {
public:
  ModuleEmitter(const ir::Module &m, const SourceFile &source,
                llvm::LLVMContext &context, llvm::Module &out)
      : module_(m), source_(source), context_(context), out_(out),
        b_(context) {}

  void run() {
    declareRuntime();
    const ir::Function &main = *module_.functions[module_.main];
    // The recursion counters. main itself is the first active call.
    depth_ = global(b_.getInt32Ty(), b_.getInt32(1), "wc.depth");
    words_ = global(b_.getInt64Ty(), b_.getInt64(main.frameWords), "wc.words");

    for (std::size_t i = 0; i < module_.functions.size(); ++i) {
      const ir::Function &f = *module_.functions[i];
      bool isMain = i == module_.main;
      // Program names cannot contain '.', so they cannot clash with the
      // runtime.
      functions_.push_back(llvm::Function::Create(
          signature(f),
          isMain ? llvm::Function::ExternalLinkage
                 : llvm::Function::InternalLinkage,
          isMain ? std::string("wc_main") : "wc.fn." + f.name, out_));
    }
    for (std::size_t i = 0; i < module_.functions.size(); ++i)
      body(*module_.functions[i], functions_[i]);
  }

private:
  llvm::GlobalVariable *global(llvm::Type *type, llvm::Constant *init,
                               const char *name) {
    return new llvm::GlobalVariable(out_, type, false,
                                    llvm::GlobalValue::InternalLinkage, init,
                                    name);
  }

  void declareRuntime() {
    auto declare = [&](const char *name, std::vector<llvm::Type *> params) {
      return out_.getOrInsertFunction(
          name, llvm::FunctionType::get(b_.getVoidTy(), params, false));
    };
    printInt_ = declare("wc_print_int", {b_.getInt64Ty()});
    printFloat_ = declare("wc_print_float", {b_.getDoubleTy()});
    printBool_ = declare("wc_print_bool", {b_.getInt32Ty()});
    trap_ = declare("wc_trap",
                    {b_.getInt32Ty(), b_.getInt32Ty(), b_.getInt32Ty()});
    auto *trapFunction = llvm::cast<llvm::Function>(trap_.getCallee());
    trapFunction->setDoesNotReturn();
    trapFunction->addFnAttr(llvm::Attribute::Cold);
  }

  // The type of a value in memory. Recursion is bounded by kMaxNesting.
  llvm::Type *lower(const Type *t) {
    switch (t->kind) {
    case TypeKind::Int:
      return b_.getInt64Ty();
    case TypeKind::Float:
      return b_.getDoubleTy();
    case TypeKind::Bool:
      return b_.getInt1Ty();
    case TypeKind::Array:
      return llvm::ArrayType::get(lower(t->element), t->length);
    case TypeKind::Struct: {
      llvm::StructType *&s = structs_[t->structIndex];
      if (!s) {
        std::vector<llvm::Type *> fields;
        const StructInfo &info = module_.types->structAt(t->structIndex);
        for (const StructField &f : info.fields)
          fields.push_back(lower(f.type));
        s = llvm::StructType::create(context_, fields, info.name);
      }
      return s;
    }
    default:
      return b_.getVoidTy();
    }
  }

  // Aggregates are passed by address; an aggregate result is written through a
  // leading pointer parameter.
  llvm::FunctionType *signature(const ir::Function &f) {
    std::vector<llvm::Type *> params;
    llvm::Type *result = b_.getVoidTy();
    if (f.result->isAggregate())
      params.push_back(b_.getPtrTy());
    else if (f.result->isScalar())
      result = lower(f.result);
    for (const Type *p : f.params)
      params.push_back(p->isAggregate() ? b_.getPtrTy() : lower(p));
    return llvm::FunctionType::get(result, params, false);
  }

  llvm::BasicBlock *newBlock(const char *name) {
    return llvm::BasicBlock::Create(context_, name, current_);
  }

  // Branches to a trap if `condition` holds, and continues otherwise.
  void trapIf(llvm::Value *condition, TrapKind kind, std::uint32_t offset) {
    llvm::BasicBlock *fail = newBlock("trap");
    llvm::BasicBlock *next = newBlock("ok");
    b_.CreateCondBr(condition, fail, next,
                    llvm::MDBuilder(context_).createBranchWeights(1, 1 << 20));
    b_.SetInsertPoint(fail);
    LineColumn at = source_.locate(offset);
    b_.CreateCall(trap_, {b_.getInt32(static_cast<std::uint32_t>(kind)),
                          b_.getInt32(at.line), b_.getInt32(at.column)});
    b_.CreateUnreachable();
    b_.SetInsertPoint(next);
  }

  void body(const ir::Function &f, llvm::Function *out) {
    current_ = out;
    firstParameter_ = f.result->isAggregate() ? 1 : 0;
    values_.clear();
    slots_.clear();
    std::unordered_map<const ir::BasicBlock *, llvm::BasicBlock *> starts, ends;
    std::vector<ir::BasicBlock *> order = ir::reversePostorder(f);
    for (const ir::BasicBlock *block : order)
      starts[block] = newBlock("b");

    // All slots are allocated in the entry block, so loops do not grow the
    // stack.
    b_.SetInsertPoint(starts[f.entry()]);
    for (const Type *t : f.slots)
      slots_.push_back(b_.CreateAlloca(lower(t)));

    std::vector<const Instr *> phis;
    // Reverse postorder emits a definition before every use except phi uses.
    for (const ir::BasicBlock *block : order) {
      b_.SetInsertPoint(starts[block]);
      for (const auto &i : block->instrs) {
        if (i->op == Opcode::Phi) {
          values_[i.get()] = b_.CreatePHI(
              lower(i->type), static_cast<unsigned>(i->operands.size()));
          phis.push_back(i.get());
        } else if (i->op == Opcode::Br) {
          b_.CreateBr(starts.at(i->targets[0]));
        } else if (i->op == Opcode::CondBr) {
          b_.CreateCondBr(value(i->operands[0]), starts.at(i->targets[0]),
                          starts.at(i->targets[1]));
        } else {
          values_[i.get()] = instruction(*i);
        }
      }
      // Checks split a block; phi edges come from the last piece.
      ends[block] = b_.GetInsertBlock();
    }
    for (const Instr *phi : phis) {
      auto *out_phi = llvm::cast<llvm::PHINode>(values_.at(phi));
      for (std::size_t k = 0; k < phi->operands.size(); ++k)
        out_phi->addIncoming(value(phi->operands[k]),
                             ends.at(phi->incoming[k]));
    }
  }

  llvm::Value *value(const Instr *i) { return values_.at(i); }

  llvm::Value *instruction(const Instr &i) {
    auto op = [&](std::size_t k) { return value(i.operands[k]); };
    bool isFloat = !i.operands.empty() &&
                   i.operands[0]->type->kind == TypeKind::Float;
    switch (i.op) {
    case Opcode::Const:
      if (i.type->kind == TypeKind::Float)
        return llvm::ConstantFP::get(b_.getDoubleTy(), i.floatValue);
      if (i.type->kind == TypeKind::Bool)
        return b_.getInt1(i.intValue != 0);
      return b_.getInt64(static_cast<std::uint64_t>(i.intValue));
    case Opcode::Param:
      return current_->getArg(firstParameter_ + i.index);
    case Opcode::ResultAddr:
      return current_->getArg(0);
    case Opcode::Add:
      return b_.CreateAdd(op(0), op(1));
    case Opcode::Sub:
      return b_.CreateSub(op(0), op(1));
    case Opcode::Mul:
      return b_.CreateMul(op(0), op(1));
    case Opcode::Neg:
      return b_.CreateNeg(op(0));
    case Opcode::SDiv:
    case Opcode::SRem:
      return division(i);
    case Opcode::FAdd:
      return b_.CreateFAdd(op(0), op(1));
    case Opcode::FSub:
      return b_.CreateFSub(op(0), op(1));
    case Opcode::FMul:
      return b_.CreateFMul(op(0), op(1));
    case Opcode::FDiv:
      return b_.CreateFDiv(op(0), op(1));
    case Opcode::FNeg:
      return b_.CreateFNeg(op(0));
    // != is true for NaN ("unordered"); every other comparison is false.
    case Opcode::Eq:
      return isFloat ? b_.CreateFCmpOEQ(op(0), op(1))
                     : b_.CreateICmpEQ(op(0), op(1));
    case Opcode::Ne:
      return isFloat ? b_.CreateFCmpUNE(op(0), op(1))
                     : b_.CreateICmpNE(op(0), op(1));
    case Opcode::Lt:
      return isFloat ? b_.CreateFCmpOLT(op(0), op(1))
                     : b_.CreateICmpSLT(op(0), op(1));
    case Opcode::Le:
      return isFloat ? b_.CreateFCmpOLE(op(0), op(1))
                     : b_.CreateICmpSLE(op(0), op(1));
    case Opcode::Gt:
      return isFloat ? b_.CreateFCmpOGT(op(0), op(1))
                     : b_.CreateICmpSGT(op(0), op(1));
    case Opcode::Ge:
      return isFloat ? b_.CreateFCmpOGE(op(0), op(1))
                     : b_.CreateICmpSGE(op(0), op(1));
    case Opcode::Not:
      return b_.CreateNot(op(0));
    case Opcode::IntToFloat:
      return b_.CreateSIToFP(op(0), b_.getDoubleTy());
    case Opcode::FloatToInt:
      return b_.CreateIntrinsic(llvm::Intrinsic::fptosi_sat,
                                {b_.getInt64Ty(), b_.getDoubleTy()}, {op(0)});
    case Opcode::SlotAddr:
      return slots_[i.index];
    case Opcode::FieldAddr:
      return b_.CreateStructGEP(lower(i.operands[0]->type), op(0), i.index);
    case Opcode::ElemAddr: {
      const Type *array = i.operands[0]->type;
      // Unsigned comparison also rejects negative indices.
      if (ir::mayTrap(i))
        trapIf(b_.CreateICmpUGE(op(1), b_.getInt64(array->length)),
               TrapKind::OutOfBounds, i.offset);
      return b_.CreateInBoundsGEP(lower(array), op(0), {b_.getInt64(0), op(1)});
    }
    case Opcode::Load:
      return b_.CreateLoad(lower(i.type), op(0));
    case Opcode::Store:
      b_.CreateStore(op(1), op(0));
      return nullptr;
    case Opcode::Copy:
      copy(op(0), op(1), i.operands[0]->type);
      return nullptr;
    case Opcode::Splat:
      splat(op(0), op(1), i.operands[0]->type);
      return nullptr;
    case Opcode::Enter:
      enter(i);
      return nullptr;
    case Opcode::Check: {
      llvm::Value *depth = b_.CreateLoad(b_.getInt32Ty(), depth_);
      llvm::Value *words = b_.CreateLoad(b_.getInt64Ty(), words_);
      llvm::Value *over = b_.CreateOr(
          b_.CreateICmpUGT(b_.CreateAdd(depth, b_.getInt32(i.index)),
                           b_.getInt32(kMaxCallDepth)),
          b_.CreateICmpUGT(b_.CreateAdd(words, b_.getInt64(i.words)),
                           b_.getInt64(kMaxStackWords)));
      trapIf(over, TrapKind::StackOverflow, i.offset);
      return nullptr;
    }
    case Opcode::Leave: {
      llvm::Value *depth = b_.CreateLoad(b_.getInt32Ty(), depth_);
      llvm::Value *words = b_.CreateLoad(b_.getInt64Ty(), words_);
      b_.CreateStore(b_.CreateSub(depth, b_.getInt32(1)), depth_);
      b_.CreateStore(b_.CreateSub(words, b_.getInt64(i.words)), words_);
      return nullptr;
    }
    case Opcode::Call: {
      std::vector<llvm::Value *> args;
      for (std::size_t k = 0; k < i.operands.size(); ++k)
        args.push_back(op(k));
      return b_.CreateCall(functions_[i.index], args);
    }
    case Opcode::Print:
      switch (i.operands[0]->type->kind) {
      case TypeKind::Int:
        b_.CreateCall(printInt_, {op(0)});
        break;
      case TypeKind::Float:
        b_.CreateCall(printFloat_, {op(0)});
        break;
      default:
        b_.CreateCall(printBool_, {b_.CreateZExt(op(0), b_.getInt32Ty())});
        break;
      }
      return nullptr;
    case Opcode::Ret:
      if (i.operands.empty())
        b_.CreateRetVoid();
      else
        b_.CreateRet(op(0));
      return nullptr;
    case Opcode::Phi:
    case Opcode::Br:
    case Opcode::CondBr:
      break; // Handled by body().
    }
    return nullptr;
  }

  llvm::Value *division(const Instr &i) {
    llvm::Value *x = value(i.operands[0]);
    llvm::Value *y = value(i.operands[1]);
    bool checked = ir::mayTrap(i);
    if (checked)
      trapIf(b_.CreateICmpEQ(y, b_.getInt64(0)), TrapKind::DivByZero, i.offset);
    llvm::Value *minusOne = b_.getInt64(~std::uint64_t{0});
    if (i.op == Opcode::SDiv) {
      if (checked)
        trapIf(b_.CreateAnd(
                   b_.CreateICmpEQ(x, b_.getInt64(std::uint64_t{1} << 63)),
                   b_.CreateICmpEQ(y, minusOne)),
               TrapKind::IntOverflow, i.offset);
      return b_.CreateSDiv(x, y);
    }
    // x % -1 is 0, but srem of the minimum by -1 is undefined in LLVM (and
    // faults on x86). x % 1 is also 0, so divide by 1 instead.
    llvm::Value *safe =
        b_.CreateSelect(b_.CreateICmpEQ(y, minusOne), b_.getInt64(1), y);
    return b_.CreateSRem(x, safe);
  }

  void enter(const Instr &i) {
    llvm::Value *depth = b_.CreateLoad(b_.getInt32Ty(), depth_);
    llvm::Value *words = b_.CreateLoad(b_.getInt64Ty(), words_);
    llvm::Value *after = b_.CreateAdd(words, b_.getInt64(i.words));
    llvm::Value *over = b_.CreateOr(
        b_.CreateICmpUGE(depth, b_.getInt32(kMaxCallDepth)),
        b_.CreateICmpUGT(after, b_.getInt64(kMaxStackWords)));
    trapIf(over, TrapKind::StackOverflow, i.offset);
    b_.CreateStore(b_.CreateAdd(depth, b_.getInt32(1)), depth_);
    b_.CreateStore(after, words_);
  }

  // memmove: source and destination may be the same object.
  void copy(llvm::Value *to, llvm::Value *from, const Type *type) {
    std::uint64_t bytes = out_.getDataLayout().getTypeAllocSize(lower(type));
    b_.CreateMemMove(to, llvm::MaybeAlign(), from, llvm::MaybeAlign(), bytes);
  }

  void splat(llvm::Value *array, llvm::Value *element, const Type *type) {
    llvm::BasicBlock *before = b_.GetInsertBlock();
    llvm::BasicBlock *loop = newBlock("splat");
    llvm::BasicBlock *done = newBlock("splat.done");
    b_.CreateBr(loop);
    b_.SetInsertPoint(loop);
    llvm::PHINode *index = b_.CreatePHI(b_.getInt64Ty(), 2);
    index->addIncoming(b_.getInt64(0), before);
    llvm::Value *slot =
        b_.CreateInBoundsGEP(lower(type), array, {b_.getInt64(0), index});
    if (type->element->isAggregate())
      copy(slot, element, type->element);
    else
      b_.CreateStore(element, slot);
    llvm::Value *next = b_.CreateAdd(index, b_.getInt64(1));
    index->addIncoming(next, loop);
    b_.CreateCondBr(b_.CreateICmpEQ(next, b_.getInt64(type->length)), done,
                    loop);
    b_.SetInsertPoint(done);
  }

  const ir::Module &module_;
  const SourceFile &source_;
  llvm::LLVMContext &context_;
  llvm::Module &out_;
  llvm::IRBuilder<> b_;

  llvm::GlobalVariable *depth_ = nullptr;
  llvm::GlobalVariable *words_ = nullptr;
  llvm::FunctionCallee printInt_, printFloat_, printBool_, trap_;
  std::vector<llvm::Function *> functions_;
  std::unordered_map<std::uint32_t, llvm::StructType *> structs_;

  llvm::Function *current_ = nullptr;
  unsigned firstParameter_ = 0; // Skips the result address, if any.
  std::unordered_map<const Instr *, llvm::Value *> values_;
  std::vector<llvm::AllocaInst *> slots_;
};

llvm::TargetMachine *createMachine(const BackendOptions &options,
                                   std::string &error) {
  static std::once_flag once;
  std::call_once(once, [] {
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
  });
  std::string triple = llvm::sys::getDefaultTargetTriple();
  const llvm::Target *target =
      llvm::TargetRegistry::lookupTarget(triple, error);
  if (!target)
    return nullptr;
  llvm::TargetOptions targetOptions;
  targetOptions.AllowFPOpFusion = llvm::FPOpFusion::Strict;
  return target->createTargetMachine(
      triple, "generic", "", targetOptions, llvm::Reloc::PIC_, std::nullopt,
      options.llvmO2 ? llvm::CodeGenOptLevel::Default
                     : llvm::CodeGenOptLevel::None);
}

// Builds, verifies and optionally optimises the LLVM module.
std::unique_ptr<llvm::Module>
translate(const ir::Module &m, const SourceFile &source,
          const BackendOptions &options, llvm::LLVMContext &context,
          llvm::TargetMachine &machine, std::string &error) {
  auto out = std::make_unique<llvm::Module>(source.name(), context);
  out->setTargetTriple(machine.getTargetTriple().str());
  out->setDataLayout(machine.createDataLayout());
  ModuleEmitter(m, source, context, *out).run();

  llvm::raw_string_ostream stream(error);
  if (llvm::verifyModule(*out, &stream))
    return nullptr;

  if (options.llvmO2) {
    llvm::LoopAnalysisManager loops;
    llvm::FunctionAnalysisManager functions;
    llvm::CGSCCAnalysisManager components;
    llvm::ModuleAnalysisManager modules;
    llvm::PassBuilder builder(&machine);
    builder.registerModuleAnalyses(modules);
    builder.registerCGSCCAnalyses(components);
    builder.registerFunctionAnalyses(functions);
    builder.registerLoopAnalyses(loops);
    builder.crossRegisterProxies(loops, functions, components, modules);
    builder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2)
        .run(*out, modules);
  }
  return out;
}

bool link(const std::string &object, const std::string &output,
          std::string &error) {
  llvm::StringRef linker = WC_LINKER;
  llvm::StringRef args[] = {
      linker, object, WC_RUNTIME_LIBRARY, "-o", output, "-pthread"};
  int status = llvm::sys::ExecuteAndWait(linker, args, std::nullopt, {}, 0, 0,
                                         &error);
  if (status != 0 && error.empty())
    error = "linker failed with status " + std::to_string(status);
  return status == 0;
}

} // namespace

bool emitLlvmIr(const ir::Module &m, const SourceFile &source,
                const BackendOptions &options, std::string &out,
                std::string &error) {
  std::unique_ptr<llvm::TargetMachine> machine(createMachine(options, error));
  if (!machine)
    return false;
  llvm::LLVMContext context;
  auto module = translate(m, source, options, context, *machine, error);
  if (!module)
    return false;
  llvm::raw_string_ostream stream(out);
  module->print(stream, nullptr);
  return true;
}

bool buildExecutable(const ir::Module &m, const SourceFile &source,
                     const BackendOptions &options, const std::string &output,
                     std::string &error) {
  std::unique_ptr<llvm::TargetMachine> machine(createMachine(options, error));
  if (!machine)
    return false;
  llvm::LLVMContext context;
  auto module = translate(m, source, options, context, *machine, error);
  if (!module)
    return false;

  std::string object = output + ".o";
  {
    std::error_code code;
    llvm::raw_fd_ostream stream(object, code, llvm::sys::fs::OF_None);
    if (code) {
      error = "cannot write " + object + ": " + code.message();
      return false;
    }
    llvm::legacy::PassManager emit;
    if (machine->addPassesToEmitFile(emit, stream, nullptr,
                                     llvm::CodeGenFileType::ObjectFile)) {
      error = "this target cannot emit object files";
      return false;
    }
    emit.run(*module);
  }
  bool linked = link(object, output, error);
  llvm::sys::fs::remove(object);
  return linked;
}

} // namespace wc
