# LLVM ORC JIT Destructor Issue

> Minimal reproducer demonstrating missing `.fini_array` (destructor) execution in LLVM ORC JIT when loading native object files.

## Overview

This repository demonstrates a bug in LLVM's ORC JIT (`ELFNixPlatform`) where **destructors declared with `__attribute__((destructor))` are not executed** when code is loaded from pre-compiled object files (`.o`), despite working correctly when loaded from LLVM IR (`.ll`).

The test case is derived from [`llvm/examples/OrcV2Examples/LLJITWithInitializers`](https://github.com/llvm/llvm-project/tree/main/llvm/examples/OrcV2Examples/LLJITWithInitializers), with helper functions adapted from [`llvm/examples/OrcV2Examples/ExampleModules.h`](https://github.com/llvm/llvm-project/blob/main/llvm/examples/OrcV2Examples/ExampleModules.h).

## The Issue

When using LLVM ORC JIT to load code containing `__attribute__((constructor))` and `__attribute__((destructor))` functions:

| Input Format | Constructor (`.init_array`) | Destructor (`.fini_array`) |
|--------------|----------------------------|---------------------------|
| LLVM IR (`.ll`) | Runs correctly | Runs correctly |
| Object file (`.o`) | Runs correctly | **Does NOT run** |

## Project Structure

| File | Description |
|------|-------------|
| `src.cc` | Source code with constructor (`init`) and destructor (`cleanup`) functions |
| `src.ll` | LLVM IR generated from `src.cc` |
| `src.o` | Native object file compiled from `src.ll` |
| `runner.cc` | ORC JIT runner that loads and executes the code |
| `prepare.sh` | Script to compile `src.cc` to `.ll` and `.o` files |
| `runner_from_ll.sh` | Build and run using LLVM IR input (works correctly) |
| `runner_from_obj.sh` | Build and run using object file input (destructor missing) |

## How to Reproduce

### Prerequisites

- LLVM/Clang installed (tested with LLVM 18+)
- `llvm-config` available in PATH

### Steps

1. **Prepare the source files:**
   ```bash
   bash prepare.sh
   ```

2. **Test with LLVM IR (this works):**
   ```bash
   bash runner_from_ll.sh
   ```
   Expected: No assertion failure, program exits successfully.

3. **Test with object file (this fails):**
   ```bash
   bash runner_from_obj.sh
   ```
   Expected: Assertion failure `"Deinitializers did not run"`.

## Expected Behavior

Both constructor and destructor should run regardless of whether the code is loaded from:
- LLVM IR (`.ll` file) via `addIRModule()`
- Object file (`.o` file) via `addObjectFile()`

## Actual Behavior

- **From IR**: ✅ Both `init()` and `cleanup()` run
- **From Object**: ❌ Only `init()` runs, `cleanup()` is never called

## Technical Details

### Source Code (`src.cc`)

```cpp
extern int InitializersRunFlag;
extern int DeinitializersRunFlag;

__attribute__((destructor)) void cleanup() { DeinitializersRunFlag = 1; }
__attribute__((constructor)) void init() { InitializersRunFlag = 1; }
```

### Runner Logic (`runner.cc`)

The runner:
1. Creates an LLJIT instance
2. Sets up a JITDylib with process symbol lookup
3. Defines two external flags (`InitializersRunFlag`, `DeinitializersRunFlag`) as absolute symbols
4. Loads code from either `.ll` or `.o` file (controlled by `FROM_OBJ_FILE` macro)
5. Calls `jit->initialize()` and `jit->deinitialize()`
6. Asserts both flags are set to 1

### Key Difference: Platform Support Mechanisms

LLVM ORC JIT provides two different platform support mechanisms for handling initializers (constructors) and deinitializers (destructors):

#### 1. GenericLLVMIRPlatformSupport (used with IR modules)

When no platform is explicitly set, `LLJITBuilder` defaults to `GenericLLVMIRPlatformSupport`:

```cpp
LLJITBuilder().create()  // Uses GenericLLVMIRPlatformSupport by default
```

**How it handles ctor/dtor:**
- Scans LLVM IR modules for `llvm.global_ctors` and `llvm.global_dtors` arrays
- Extracts function pointers directly from the IR metadata
- Stores both initializers and deinitializers in internal data structures
- On `initialize()`: Iterates and calls all collected constructor functions
- On `deinitialize()`: Iterates and calls all collected destructor functions

**Key point:** This works at the IR level, where `llvm.global_ctors` and `llvm.global_dtors` are explicitly represented as module-level arrays.

#### 2. ELFNixPlatformSupport (used with object files)

When loading object files, you must use `ExecutorNativePlatform` which sets up `ELFNixPlatform` (on Linux):

```cpp
LLJITBuilder()
    .setPlatformSetUp(llvm::orc::ExecutorNativePlatform(LibOrcRtPath))
    .create()
```

**How it handles ctor/dtor:**
- Relies on the ORC runtime library (`liborc_rt`) running in the executor
- Uses ELF-specific sections: `.init_array` (constructors) and `.fini_array` (destructors)
- The runtime registers initializers/deinitializers by parsing these ELF sections
- On `initialize()`: The ORC runtime executes functions in `.init_array` ✅
- On `deinitialize()`: **Should** execute functions in `.fini_array`, but this appears broken ❌

#### The Root Cause

The issue lies in how `ELFNixPlatform` handles the `.fini_array` section:

| Aspect | GenericLLVMIRPlatformSupport | ELFNixPlatformSupport |
|--------|------------------------------|----------------------|
| Input format | LLVM IR | ELF object files |
| Ctor source | `llvm.global_ctors` metadata | `.init_array` section |
| Dtor source | `llvm.global_dtors` metadata | `.fini_array` section |
| Ctor execution | ✅ Works | ✅ Works |
| Dtor execution | ✅ Works | ❌ **Broken** |

When compiling `src.cc` to `src.o`, the compiler transforms:
- `__attribute__((constructor))` → entry in `.init_array` section
- `__attribute__((destructor))` → entry in `.fini_array` section

The ELFNixPlatform correctly processes `.init_array` during initialization, but fails to properly register or execute the `.fini_array` entries during deinitialization.

#### Why GenericLLVMIRPlatformSupport Can't Help with Object Files

You might wonder: can we use `GenericLLVMIRPlatformSupport` with object files? No, because:

1. Object files don't contain `llvm.global_ctors`/`llvm.global_dtors` - these are IR-level constructs
2. After compilation to native code, this information only exists in `.init_array`/`.fini_array` ELF sections
3. `GenericLLVMIRPlatformSupport` has no mechanism to parse ELF sections

This is why `ExecutorNativePlatform` (which uses `ELFNixPlatform` on Linux) is required for object file support - but its `.fini_array` handling appears to be incomplete or buggy.

## Possible Solution

Based on analysis of the LLVM source code at `/root/llvm-project`, the fix requires coordinated changes across multiple components.

### Current Architecture Analysis

#### How `.init_array` Currently Works

**1. Section Recognition (`llvm/lib/ExecutionEngine/Orc/Shared/ObjectFormats.cpp:41-48`)**

```cpp
// Only init sections are recognized - NO fini sections!
StringRef ELFInitSectionNames[3]{
    ELFInitArrayFuncSectionName,   // ".init_array"
    ELFInitFuncSectionName,        // ".init"
    ELFCtorArrayFuncSectionName,   // ".ctors"
};

bool isELFInitializerSection(StringRef SecName) {
  for (StringRef InitSection : ELFInitSectionNames) {
    StringRef Name = SecName;
    if (Name.consume_front(InitSection) && (Name.empty() || Name[0] == '.'))
      return true;
  }
  return false;
}
```

**2. Init Section Registration (`llvm/lib/ExecutionEngine/Orc/ELFNixPlatform.cpp:905-985`)**

The `ELFNixPlatformPlugin::registerInitSections()` method:
- Finds all sections matching `isELFInitializerSection()`
- Sorts them by priority (`.init_array.N`)
- Registers via `G.allocActions()` with `RegisterInitSections.Addr` and `DeregisterInitSections.Addr`

```cpp
// Current: Only registers init sections, no fini handling
G.allocActions().push_back(
    {cantFail(WrapperFunctionCall::Create<SPSRegisterInitSectionsArgs>(
         MP.RegisterInitSections.Addr, HeaderAddr, ELFNixPlatformSecs)),
     cantFail(WrapperFunctionCall::Create<SPSRegisterInitSectionsArgs>(
         MP.DeregisterInitSections.Addr, HeaderAddr, ELFNixPlatformSecs))});
```

**3. Runtime Functions (`llvm/include/llvm/ExecutionEngine/Orc/ELFNixPlatform.h:261-264`)**

```cpp
// Current runtime function declarations - NO fini equivalents
RuntimeFunction RegisterInitSections{
    ES.intern("__orc_rt_elfnix_register_init_sections")};
RuntimeFunction DeregisterInitSections{
    ES.intern("__orc_rt_elfnix_deregister_init_sections")};
```

**4. Runtime Storage (`compiler-rt/lib/orc/elfnix_platform.cpp:67-80`)**

```cpp
struct PerJITDylibState {
  std::string Name;
  void *Header = nullptr;
  size_t RefCount = 0;
  size_t LinkedAgainstRefCount = 0;
  bool AllowReinitialization = false;
  AtExitsVector AtExits;
  std::vector<PerJITDylibState *> Deps;
  RecordSectionsTracker<void (*)()> RecordedInits;  // NO RecordedFinis!
  // ...
};
```

**5. Init Execution (`compiler-rt/lib/orc/elfnix_platform.cpp:435-452`)**

```cpp
Error ELFNixPlatformRuntimeState::runInits(
    std::unique_lock<std::recursive_mutex> &JDStatesLock,
    PerJITDylibState &JDS) {
  std::vector<span<void (*)()>> InitSections;
  InitSections.reserve(JDS.RecordedInits.numNewSections());

  JDS.RecordedInits.processNewSections(
      [&](span<void (*)()> Inits) { InitSections.push_back(Inits); });

  JDStatesLock.unlock();
  for (auto Sec : InitSections)
    for (auto *Init : Sec)
      Init();
  JDStatesLock.lock();

  return Error::success();
}
// NO corresponding runFinis() method exists!
```

### Proposed Changes

#### 1. Add `isELFFinalizerSection()` in ObjectFormats

**File:** `llvm/lib/ExecutionEngine/Orc/Shared/ObjectFormats.cpp`

```cpp
// Add fini section names array (mirrors ELFInitSectionNames)
StringRef ELFFiniSectionNames[3]{
    ELFFiniArrayFuncSectionName,   // ".fini_array"
    ELFFiniFuncSectionName,        // ".fini"
    ELFDtorArrayFuncSectionName,   // ".dtors"
};

// Add new function to recognize finalizer sections
bool isELFFinalizerSection(StringRef SecName) {
  for (StringRef FiniSection : ELFFiniSectionNames) {
    StringRef Name = SecName;
    if (Name.consume_front(FiniSection) && (Name.empty() || Name[0] == '.'))
      return true;
  }
  return false;
}
```

**File:** `llvm/include/llvm/ExecutionEngine/Orc/Shared/ObjectFormats.h`

```cpp
// Add declaration
LLVM_ABI extern StringRef ELFFiniSectionNames[3];
LLVM_ABI bool isELFFinalizerSection(StringRef SecName);
```

#### 2. Add Fini Runtime Functions in ELFNixPlatform

**File:** `llvm/include/llvm/ExecutionEngine/Orc/ELFNixPlatform.h`

```cpp
// Add after RegisterInitSections/DeregisterInitSections (around line 264)
RuntimeFunction RegisterFiniSections{
    ES.intern("__orc_rt_elfnix_register_fini_sections")};
RuntimeFunction DeregisterFiniSections{
    ES.intern("__orc_rt_elfnix_deregister_fini_sections")};
```

#### 3. Register Fini Sections During Bootstrap

**File:** `llvm/lib/ExecutionEngine/Orc/ELFNixPlatform.cpp`

In constructor, add fini function lookup (around line 409):

```cpp
// Add to the SymbolLookupSet in ES.lookup()
if ((Err = ES.lookup(
             makeJITDylibSearchOrder(&PlatformJD),
             SymbolLookupSet(
                 {PlatformBootstrap.Name, PlatformShutdown.Name,
                  RegisterJITDylib.Name, DeregisterJITDylib.Name,
                  RegisterInitSections.Name, DeregisterInitSections.Name,
                  RegisterFiniSections.Name, DeregisterFiniSections.Name,  // NEW
                  RegisterObjectSections.Name,
                  DeregisterObjectSections.Name, CreatePThreadKey.Name}))
           .takeError()))
  return;
```

In `bootstrapPipelineRecordRuntimeFunctions()` (around line 648):

```cpp
// Add to RuntimeSymbols array
{*MP.RegisterFiniSections.Name, &MP.RegisterFiniSections.Addr},
{*MP.DeregisterFiniSections.Name, &MP.DeregisterFiniSections.Addr},
```

#### 4. Add `registerFiniSections()` Method

**File:** `llvm/lib/ExecutionEngine/Orc/ELFNixPlatform.cpp`

Add new method in `ELFNixPlatformPlugin` (after `registerInitSections()`):

```cpp
Error ELFNixPlatform::ELFNixPlatformPlugin::registerFiniSections(
    jitlink::LinkGraph &G, JITDylib &JD, bool IsBootstrapping) {
  SmallVector<ExecutorAddrRange> ELFNixFiniSecs;
  LLVM_DEBUG(dbgs() << "ELFNixPlatform::registerFiniSections\n");

  SmallVector<jitlink::Section *> OrderedFiniSections;
  for (auto &Sec : G.sections())
    if (isELFFinalizerSection(Sec.getName()))
      OrderedFiniSections.push_back(&Sec);

  // Sort by priority (reverse of init - higher priority runs later for fini)
  llvm::sort(OrderedFiniSections, [](const jitlink::Section *LHS,
                                     const jitlink::Section *RHS) {
    if (LHS->getName().starts_with(".fini_array")) {
      if (RHS->getName().starts_with(".fini_array")) {
        StringRef LHSPrioStr(LHS->getName());
        StringRef RHSPrioStr(RHS->getName());
        uint64_t LHSPriority;
        bool LHSHasPriority = LHSPrioStr.consume_front(".fini_array.") &&
                              !LHSPrioStr.getAsInteger(10, LHSPriority);
        uint64_t RHSPriority;
        bool RHSHasPriority = RHSPrioStr.consume_front(".fini_array.") &&
                              !RHSPrioStr.getAsInteger(10, RHSPriority);
        if (LHSHasPriority)
          return RHSHasPriority ? LHSPriority < RHSPriority : true;
        else if (RHSHasPriority)
          return false;
      } else {
        return true;
      }
    }
    return LHS->getName() < RHS->getName();
  });

  for (auto *Sec : OrderedFiniSections)
    ELFNixFiniSecs.push_back(jitlink::SectionRange(*Sec).getRange());

  if (ELFNixFiniSecs.empty())
    return Error::success();

  ExecutorAddr HeaderAddr;
  {
    std::lock_guard<std::mutex> Lock(MP.PlatformMutex);
    auto I = MP.JITDylibToHandleAddr.find(&JD);
    assert(I != MP.JITDylibToHandleAddr.end() && "No header registered for JD");
    HeaderAddr = I->second;
  }

  using SPSRegisterFiniSectionsArgs =
      SPSArgList<SPSExecutorAddr, SPSSequence<SPSExecutorAddrRange>>;

  if (LLVM_UNLIKELY(IsBootstrapping)) {
    MP.Bootstrap.load()->addArgumentsToRTFnMap(
        &MP.RegisterFiniSections, &MP.DeregisterFiniSections,
        getArgDataBufferType<SPSRegisterFiniSectionsArgs>(HeaderAddr,
                                                          ELFNixFiniSecs),
        getArgDataBufferType<SPSRegisterFiniSectionsArgs>(HeaderAddr,
                                                          ELFNixFiniSecs));
    return Error::success();
  }

  G.allocActions().push_back(
      {cantFail(WrapperFunctionCall::Create<SPSRegisterFiniSectionsArgs>(
           MP.RegisterFiniSections.Addr, HeaderAddr, ELFNixFiniSecs)),
       cantFail(WrapperFunctionCall::Create<SPSRegisterFiniSectionsArgs>(
           MP.DeregisterFiniSections.Addr, HeaderAddr, ELFNixFiniSecs))});

  return Error::success();
}
```

#### 5. Call `registerFiniSections()` in `modifyPassConfig()`

**File:** `llvm/lib/ExecutionEngine/Orc/ELFNixPlatform.cpp`

In `modifyPassConfig()` (around line 772), add after the init sections registration:

```cpp
// Add passes to record initializers
Config.PostFixupPasses.push_back([this, &JD = MR.getTargetJITDylib(),
                                  InBootstrapPhase](jitlink::LinkGraph &G) {
  return registerInitSections(G, JD, InBootstrapPhase);
});

// NEW: Add passes to record finalizers
Config.PostFixupPasses.push_back([this, &JD = MR.getTargetJITDylib(),
                                  InBootstrapPhase](jitlink::LinkGraph &G) {
  return registerFiniSections(G, JD, InBootstrapPhase);
});
```

#### 6. Add Fini Tracking in ORC Runtime

**File:** `compiler-rt/lib/orc/elfnix_platform.cpp`

Update `PerJITDylibState` struct (around line 67):

```cpp
struct PerJITDylibState {
  std::string Name;
  void *Header = nullptr;
  size_t RefCount = 0;
  size_t LinkedAgainstRefCount = 0;
  bool AllowReinitialization = false;
  AtExitsVector AtExits;
  std::vector<PerJITDylibState *> Deps;
  RecordSectionsTracker<void (*)()> RecordedInits;
  RecordSectionsTracker<void (*)()> RecordedFinis;  // NEW

  bool referenced() const {
    return LinkedAgainstRefCount != 0 || RefCount != 0;
  }
};
```

Add to `ELFNixPlatformRuntimeState` class (around line 99):

```cpp
Error registerFinis(ExecutorAddr HeaderAddr,
                    std::vector<ExecutorAddrRange> Finis);
Error deregisterFinis(ExecutorAddr HeaderAddr,
                      std::vector<ExecutorAddrRange> Finis);
```

Implement the methods:

```cpp
Error ELFNixPlatformRuntimeState::registerFinis(
    ExecutorAddr HeaderAddr, std::vector<ExecutorAddrRange> Finis) {
  std::lock_guard<std::recursive_mutex> Lock(JDStatesMutex);
  PerJITDylibState *JDS =
      getJITDylibStateByHeaderAddr(HeaderAddr.toPtr<void *>());

  if (!JDS) {
    std::ostringstream ErrStream;
    ErrStream << "Could not register fini sections for unrecognized header "
              << HeaderAddr.toPtr<void *>();
    return make_error<StringError>(ErrStream.str());
  }

  for (auto &F : Finis) {
    JDS->RecordedFinis.add(F.toSpan<void (*)()>());
  }

  return Error::success();
}

Error ELFNixPlatformRuntimeState::deregisterFinis(
    ExecutorAddr HeaderAddr, std::vector<ExecutorAddrRange> Finis) {
  std::lock_guard<std::recursive_mutex> Lock(JDStatesMutex);
  PerJITDylibState *JDS =
      getJITDylibStateByHeaderAddr(HeaderAddr.toPtr<void *>());

  if (!JDS) {
    std::ostringstream ErrStream;
    ErrStream << "Could not deregister fini sections for unrecognized header "
              << HeaderAddr.toPtr<void *>();
    return make_error<StringError>(ErrStream.str());
  }

  for (auto &F : Finis) {
    JDS->RecordedFinis.removeIfPresent(F);
  }

  return Error::success();
}
```

#### 7. Implement `runFinis()` Method

**File:** `compiler-rt/lib/orc/elfnix_platform.cpp`

```cpp
Error ELFNixPlatformRuntimeState::runFinis(
    std::unique_lock<std::recursive_mutex> &JDStatesLock,
    PerJITDylibState &JDS) {
  std::vector<span<void (*)()>> FiniSections;

  // Collect all fini sections (both new and processed)
  JDS.RecordedFinis.reset();  // Move all to "new" for processing
  FiniSections.reserve(JDS.RecordedFinis.numNewSections());

  JDS.RecordedFinis.processNewSections(
      [&](span<void (*)()> Finis) { FiniSections.push_back(Finis); });

  JDStatesLock.unlock();

  // Run in REVERSE order (LIFO semantics)
  for (auto It = FiniSections.rbegin(); It != FiniSections.rend(); ++It) {
    auto &Sec = *It;
    for (auto FIt = Sec.rbegin(); FIt != Sec.rend(); ++FIt) {
      (*FIt)();
    }
  }

  JDStatesLock.lock();

  return Error::success();
}
```

#### 8. Call `runFinis()` During Deinitialization

**File:** `compiler-rt/lib/orc/elfnix_platform.cpp`

Update `dlcloseInitialize()` (around line 602):

```cpp
Error ELFNixPlatformRuntimeState::dlcloseInitialize(
    std::unique_lock<std::recursive_mutex> &JDStatesLock,
    PerJITDylibState &JDS) {

  // NEW: Run fini sections BEFORE atexits (mirrors static dtor order)
  if (auto Err = runFinis(JDStatesLock, JDS))
    return Err;

  runAtExits(JDStatesLock, JDS);
  JDS.RecordedInits.reset();
  JDS.RecordedFinis.reset();  // NEW: Clear finis too

  for (auto *DepJDS : JDS.Deps)
    if (!JDS.referenced())
      if (auto Err = dlcloseInitialize(JDStatesLock, *DepJDS))
        return Err;

  return Error::success();
}
```

#### 9. Add Runtime Entry Points

**File:** `compiler-rt/lib/orc/elfnix_platform.cpp`

Add new wrapper functions (after `__orc_rt_elfnix_deregister_init_sections`):

```cpp
ORC_RT_INTERFACE orc_rt_WrapperFunctionResult
__orc_rt_elfnix_register_fini_sections(char *ArgData, size_t ArgSize) {
  return WrapperFunction<SPSError(SPSExecutorAddr,
                                  SPSSequence<SPSExecutorAddrRange>)>::
      handle(ArgData, ArgSize,
             [](ExecutorAddr HeaderAddr,
                std::vector<ExecutorAddrRange> &Finis) {
               return ELFNixPlatformRuntimeState::get().registerFinis(
                   HeaderAddr, std::move(Finis));
             })
          .release();
}

ORC_RT_INTERFACE orc_rt_WrapperFunctionResult
__orc_rt_elfnix_deregister_fini_sections(char *ArgData, size_t ArgSize) {
  return WrapperFunction<SPSError(SPSExecutorAddr,
                                  SPSSequence<SPSExecutorAddrRange>)>::
      handle(ArgData, ArgSize,
             [](ExecutorAddr HeaderAddr,
                std::vector<ExecutorAddrRange> &Finis) {
               return ELFNixPlatformRuntimeState::get().deregisterFinis(
                   HeaderAddr, std::move(Finis));
             })
          .release();
}
```

### Summary of Required Changes

| File | Changes |
|------|---------|
| `llvm/lib/ExecutionEngine/Orc/Shared/ObjectFormats.cpp` | Add `ELFFiniSectionNames[]` and `isELFFinalizerSection()` |
| `llvm/include/llvm/ExecutionEngine/Orc/Shared/ObjectFormats.h` | Declare `isELFFinalizerSection()` |
| `llvm/include/llvm/ExecutionEngine/Orc/ELFNixPlatform.h` | Add `RegisterFiniSections` and `DeregisterFiniSections` runtime functions |
| `llvm/lib/ExecutionEngine/Orc/ELFNixPlatform.cpp` | Add `registerFiniSections()`, update bootstrap lookup, update `modifyPassConfig()` |
| `compiler-rt/lib/orc/elfnix_platform.cpp` | Add `RecordedFinis` to `PerJITDylibState`, add `registerFinis()`/`deregisterFinis()`/`runFinis()`, update `dlcloseInitialize()`, add wrapper functions |

### Execution Order Semantics

The implementation must respect proper ordering:

```
Initialization:
  1. Run .init_array in priority order (lower N first)
  2. Run .ctors in registration order

Deinitialization (reverse):
  1. Run .fini_array in reverse priority order (higher N first)
  2. Run .dtors in reverse registration order
  3. Run __cxa_atexit registered functions (already handled by runAtExits)
```

This ensures LIFO semantics: the last constructor to run has its destructor run first.
