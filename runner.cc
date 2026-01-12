//===----------------------------------------------------------------------===//
// runner.cc - ORC JIT runner to test constructor/destructor execution
//
// This program demonstrates the issue where destructors (.fini_array) are not
// executed when loading code from object files via ELFNixPlatform.
//
// Build modes:
//   - Default (no defines): Loads LLVM IR (.ll file) - ctors AND dtors work
//   - WITH -DFROM_OBJ_FILE: Loads object file (.o) - only ctors work, dtors fail
//
// The test passes if both InitializersRunFlag and DeinitializersRunFlag are
// set to 1 after initialize() and deinitialize() calls.
//
// Adapted from llvm/examples/OrcV2Examples/LLJITWithInitializers
//===----------------------------------------------------------------------===//

#include <cassert>
#include <llvm/ExecutionEngine/Orc/ELFNixPlatform.h>
#include <llvm/ExecutionEngine/Orc/EPCDynamicLibrarySearchGenerator.h>
#include <llvm/ExecutionEngine/Orc/ExecutionUtils.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ObjectLinkingLayer.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>
#include <llvm/IR/Module.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/TargetSelect.h>
#include <string>

using namespace llvm;
using namespace llvm::orc;

using CtorDtor = void (*)();

//===----------------------------------------------------------------------===//
// Helper functions adapted from llvm/examples/OrcV2Examples/ExampleModules.h
//===----------------------------------------------------------------------===//

/// Convert SMDiagnostic to LLVM Error for proper error handling
inline llvm::Error createSMDiagnosticError(llvm::SMDiagnostic &Diag) {
  using namespace llvm;
  std::string Msg;
  {
    raw_string_ostream OS(Msg);
    Diag.print("", OS);
  }
  return make_error<StringError>(std::move(Msg), inconvertibleErrorCode());
}

/// Parse LLVM IR from a string buffer into a ThreadSafeModule
inline llvm::Expected<llvm::orc::ThreadSafeModule>
parseExampleModule(llvm::StringRef Source, llvm::StringRef Name) {
  using namespace llvm;
  auto Ctx = std::make_unique<LLVMContext>();
  SMDiagnostic Err;
  if (auto M = parseIR(MemoryBufferRef(Source, Name), Err, *Ctx))
    return orc::ThreadSafeModule(std::move(M), std::move(Ctx));

  return createSMDiagnosticError(Err);
}

/// Parse LLVM IR from a file into a ThreadSafeModule
inline llvm::Expected<llvm::orc::ThreadSafeModule>
parseExampleModuleFromFile(llvm::StringRef FileName) {
  using namespace llvm;
  auto Ctx = std::make_unique<LLVMContext>();
  SMDiagnostic Err;

  if (auto M = parseIRFile(FileName, Err, *Ctx))
    return orc::ThreadSafeModule(std::move(M), std::move(Ctx));

  return createSMDiagnosticError(Err);
}

//===----------------------------------------------------------------------===//
// JIT Setup Functions
//===----------------------------------------------------------------------===//

ExitOnError ExitOnErr;

/// Initialize the LLJIT instance with appropriate platform support
///
/// When FROM_OBJ_FILE is defined:
///   - Uses ExecutorNativePlatform with liborc_rt for ELF platform support
///   - This is REQUIRED for loading object files with proper init/fini handling
///   - However, .fini_array execution is currently broken (this is the bug!)
///
/// When FROM_OBJ_FILE is NOT defined:
///   - Uses default GenericLLVMIRPlatformSupport
///   - Works correctly for LLVM IR modules (both init and fini work)
std::unique_ptr<LLJIT> init() {
  InitializeNativeTarget();
  InitializeNativeTargetAsmParser();
  InitializeNativeTargetAsmPrinter();

#ifdef FROM_OBJ_FILE
  // Object file mode: requires ELFNixPlatform with ORC runtime library
  static const char *LibOrcRtPath = LIBORC_RT_PATH;
  return cantFail(
      LLJITBuilder()
          .setPlatformSetUp(llvm::orc::ExecutorNativePlatform(LibOrcRtPath))
          .create());
#else
  // LLVM IR mode: uses default GenericLLVMIRPlatformSupport
  return cantFail(LLJITBuilder().create());
#endif
}

/// Create and configure a JITDylib for the test code
///
/// Sets up:
///   - A new JITDylib named "src"
///   - Link order to main dylib and platform dylib
///   - Process symbol generator for external symbols (e.g., libc functions)
JITDylib &init_dylib(LLJIT *jit) {
  JITDylib &jit_dylib =
      cantFail(jit->getExecutionSession().createJITDylib("src"));
  jit_dylib.addToLinkOrder(jit->getMainJITDylib());
  if (auto *PlatformJD = jit->getPlatformJITDylib().get())
    jit_dylib.addToLinkOrder(*PlatformJD);

  // Add generator to look up process symbols (e.g., printf from libc)
  auto ProcessSymsGenerator =
      cantFail(llvm::orc::EPCDynamicLibrarySearchGenerator::GetForTargetProcess(
          jit->getExecutionSession()));
  jit_dylib.addGenerator(std::move(ProcessSymsGenerator));

  return jit_dylib;
}

/// Load a native object file (.o) into the JITDylib
void add_obj_file(LLJIT *jit, JITDylib &jit_dylib, std::string file_path) {
  auto buffer = MemoryBuffer::getFile(file_path);
  assert(buffer);
  ExitOnErr(jit->addObjectFile(jit_dylib, std::move(*buffer)));
}

/// Load an LLVM IR file (.ll) into the JITDylib
void add_ll_file(LLJIT *jit, JITDylib &jit_dylib, std::string file_path) {
  auto M = ExitOnErr(parseExampleModuleFromFile(file_path));
  ExitOnErr(jit->addIRModule(jit_dylib, std::move(M)));
}

/// Look up a function symbol in the JITDylib and return a typed pointer
template <typename F>
auto get_function(LLJIT *jit, JITDylib &jit_dylib, std::string function_name) {
  llvm::orc::JITDylibSearchOrder search_order;
  search_order.emplace_back(&jit_dylib,
                            llvm::orc::JITDylibLookupFlags::MatchAllSymbols);
  auto symbol = cantFail(jit->getExecutionSession().lookup(
      search_order, jit->mangleAndIntern(function_name.c_str())));
  return symbol.getAddress().toPtr<F>();
}

//===----------------------------------------------------------------------===//
// Main Test Entry Point
//===----------------------------------------------------------------------===//

int main() {
  // Step 1: Initialize the JIT
  std::unique_ptr<LLJIT> jit = init();
  auto &jit_dylib = init_dylib(jit.get());

  // Step 2: Define flags that will be set by the JIT'd constructor/destructor
  // These are exposed as absolute symbols to the JIT'd code
  int32_t InitializersRunFlag = 0;
  int32_t DeinitializersRunFlag = 0;

  ExitOnErr(jit_dylib.define(
      absoluteSymbols({{jit->mangleAndIntern("InitializersRunFlag"),
                        {ExecutorAddr::fromPtr(&InitializersRunFlag),
                         JITSymbolFlags::Exported}},
                       {jit->mangleAndIntern("DeinitializersRunFlag"),
                        {ExecutorAddr::fromPtr(&DeinitializersRunFlag),
                         JITSymbolFlags::Exported}}})));

  // Step 3: Load the test code (either .o or .ll depending on build mode)
#ifdef FROM_OBJ_FILE
  add_obj_file(jit.get(), jit_dylib, "src.o");
#else
  add_ll_file(jit.get(), jit_dylib, "src.ll");
#endif

  // Step 4: Run initializers (constructors / .init_array)
  // This should set InitializersRunFlag = 1
  cantFail(jit->initialize(jit_dylib));

  // Step 5: Run deinitializers (destructors / .fini_array)
  // This SHOULD set DeinitializersRunFlag = 1, but fails for object files!
  cantFail(jit->deinitialize(jit_dylib));

  // Step 6: Verify both flags were set
  assert(InitializersRunFlag == 1 && "Initializers did not run");
  assert(DeinitializersRunFlag == 1 && "Deinitializers did not run");

  return 0;
}
