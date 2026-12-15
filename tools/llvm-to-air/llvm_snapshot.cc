/* Capture immutable LLVM IR metadata in one native walk, not per Python query. */
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/ModuleSlotTracker.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>
#include <vector>

using namespace llvm;

class Snapshot {
  Module &M;
  ModuleSlotTracker Slots;
  DenseMap<const Value *, int64_t> Values;
  DenseMap<Type *, int64_t> Types;
  std::vector<const Value *> ValueOrder;
  std::vector<Type *> TypeOrder;

  int64_t id(const Value *V) {
    auto [it, fresh] = Values.try_emplace(V, ValueOrder.size());
    if (fresh) ValueOrder.push_back(V);
    return it->second;
  }

  int64_t typeID(Type *T) {
    auto [it, fresh] = Types.try_emplace(T, TypeOrder.size());
    if (fresh) TypeOrder.push_back(T);
    return it->second;
  }

  static StringRef linkage(const GlobalValue &V) {
    switch (V.getLinkage()) {
    case GlobalValue::InternalLinkage: return "internal";
    case GlobalValue::PrivateLinkage: return "private";
    case GlobalValue::WeakAnyLinkage: return "weak_any";
    case GlobalValue::ExternalLinkage: return "external";
    default: return "unsupported";
    }
  }

  static StringRef kind(const Value &V) {
    if (isa<Function>(V)) return "function";
    if (isa<GlobalVariable>(V)) return "global_variable";
    if (isa<Instruction>(V)) return "instruction";
    if (isa<Argument>(V)) return "argument";
    if (isa<BasicBlock>(V)) return "basic_block";
    if (isa<ConstantInt>(V)) return "constant_int";
    if (isa<ConstantFP>(V)) return "constant_fp";
    if (isa<ConstantPointerNull>(V)) return "constant_pointer_null";
    if (isa<PoisonValue>(V)) return "poison_value";
    if (isa<UndefValue>(V)) return "undef_value";
    if (isa<ConstantExpr>(V)) return "constant_expr";
    if (isa<InlineAsm>(V)) return "inline_asm";
    return "unsupported";
  }

  std::string printValue(const Value &V) {
    std::string S;
    raw_string_ostream OS(S);
    if (auto *I = dyn_cast<Instruction>(&V)) Slots.incorporateFunction(*I->getFunction());
    V.print(OS, Slots);
    return S;
  }

  json::Object value(const Value &V) {
    StringRef K = kind(V);
    json::Object R{{"kind", K}, {"type", typeID(V.getType())}};
    if (V.hasName()) R["name"] = V.getName();
    if (auto *GV = dyn_cast<GlobalValue>(&V)) {
      R["linkage"] = linkage(*GV);
      R["declaration"] = GV->isDeclaration();
    }
    if (auto *F = dyn_cast<Function>(&V)) {
      R["return"] = typeID(F->getReturnType());
      R["variadic"] = F->isVarArg();
      json::Array A, B;
      for (const auto &Arg : F->args()) A.push_back(id(&Arg));
      for (const auto &Block : *F) B.push_back(id(&Block));
      R["arguments"] = std::move(A);
      R["blocks"] = std::move(B);
      // The importer only inspects the signature line, not the function text.
      if (!F->isDeclaration()) R["text"] = StringRef(printValue(V)).split('\n').first.str();
    } else if (auto *B = dyn_cast<BasicBlock>(&V)) {
      json::Array I;
      for (const auto &Inst : *B) I.push_back(id(&Inst));
      R["instructions"] = std::move(I);
    } else if (auto *I = dyn_cast<Instruction>(&V)) {
      R["opcode"] = I->getOpcodeName();
      json::Array A;
      // Match the operand order of the existing bridge; switch keys are
      // extracted from the printed switch in that lowering.
      if (auto *S = dyn_cast<SwitchInst>(I)) {
        A.push_back(id(S->getCondition()));
        A.push_back(id(S->getDefaultDest()));
        for (const auto &C : S->cases()) A.push_back(id(C.getCaseSuccessor()));
      } else if (auto *B = dyn_cast<CondBrInst>(I)) {
        A.push_back(id(B->getCondition()));
        A.push_back(id(B->getSuccessor(1)));
        A.push_back(id(B->getSuccessor(0)));
      } else {
        for (const auto &Op : I->operands()) A.push_back(id(Op.get()));
      }
      R["operands"] = std::move(A);
      if (auto *Phi = dyn_cast<PHINode>(I)) {
        json::Array P;
        for (const auto *Pred : Phi->blocks()) P.push_back(id(Pred));
        R["predecessors"] = std::move(P);
      }
      switch (I->getOpcode()) {
      case Instruction::Call: case Instruction::ICmp: case Instruction::FCmp:
      case Instruction::GetElementPtr: case Instruction::Alloca:
      case Instruction::Load: case Instruction::Store: case Instruction::Switch:
      case Instruction::AtomicCmpXchg: case Instruction::ExtractValue:
        R["text"] = printValue(V);
        break;
      }
    } else if (auto *CI = dyn_cast<ConstantInt>(&V)) {
      SmallString<40> S;
      CI->getValue().toString(S, 10, false, false);
      R["integer"] = S.str().str();
    } else if (auto *FP = dyn_cast<ConstantFP>(&V)) {
      SmallString<40> S;
      FP->getValueAPF().bitcastToAPInt().toString(S, 16, false, false);
      R["float_bits"] = S.str().str();
    } else if (K == "constant_expr" || K == "global_variable") {
      R["text"] = printValue(V);
    }
    return R;
  }

  json::Object type(Type *T) {
    std::string Text;
    raw_string_ostream OS(Text);
    T->print(OS);
    json::Object R{{"text", Text}};
    if (T->isSized() && !M.getDataLayout().getTypeAllocSize(T).isScalable())
      R["size"] = static_cast<int64_t>(M.getDataLayout().getTypeAllocSize(T).getFixedValue());
    if (auto *S = dyn_cast<StructType>(T); S && !S->isOpaque()) {
      if (S->hasName()) R["name"] = S->getName();
      json::Array E, O;
      auto *Layout = M.getDataLayout().getStructLayout(S);
      for (unsigned I=0; I<S->getNumElements(); ++I) {
        E.push_back(typeID(S->getElementType(I)));
        O.push_back(static_cast<int64_t>(Layout->getElementOffset(I).getFixedValue()));
      }
      R["elements"] = std::move(E);
      R["offsets"] = std::move(O);
    }
    return R;
  }

public:
  Snapshot(Module &M) : M(M), Slots(&M) {}
  json::Object run() {
    json::Array F,G,S,V,T;
    for (const auto &Fn : M) F.push_back(id(&Fn));
    for (const auto &GV : M.globals()) G.push_back(id(&GV));
    for (auto *ST : M.getIdentifiedStructTypes()) S.push_back(typeID(ST));
    for (size_t I=0; I<ValueOrder.size(); ++I) V.push_back(value(*ValueOrder[I]));
    for (size_t I=0; I<TypeOrder.size(); ++I) T.push_back(type(TypeOrder[I]));
    return json::Object{{"triple", M.getTargetTriple().str()}, {"functions", std::move(F)},
      {"globals", std::move(G)}, {"structs", std::move(S)}, {"values", std::move(V)},
      {"types", std::move(T)}};
  }
};

int main(int argc, char **argv) {
  if (argc != 2) {
    errs() << "usage: llvm-snapshot INPUT.ll\n";
    return 2;
  }
  LLVMContext C;
  SMDiagnostic Error;
  auto M = parseIRFile(argv[1], Error, C);
  if (!M) { Error.print(argv[0], errs()); return 1; }
  if (verifyModule(*M, &errs())) return 1;
  outs() << json::Value(Snapshot(*M).run()) << '\n';
  return 0;
}
