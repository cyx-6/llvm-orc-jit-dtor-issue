//===----------------------------------------------------------------------===//
// src.cc - Test source with constructor and destructor attributes
//
// This file defines simple constructor and destructor functions that set
// external flags when executed. These flags are used by the JIT runner to
// verify whether the init/fini functions were properly called.
//
// When compiled:
//   - __attribute__((constructor)) -> .init_array section
//   - __attribute__((destructor))  -> .fini_array section
//===----------------------------------------------------------------------===//

// External flags defined in the JIT runner (runner.cc)
// These are provided as absolute symbols to the JIT'd code
extern int InitializersRunFlag;
extern int DeinitializersRunFlag;

// Destructor: Should be called during JIT deinitialization
// Sets DeinitializersRunFlag to 1 to indicate successful execution
__attribute__((destructor)) void cleanup() { DeinitializersRunFlag = 1; }

// Constructor: Should be called during JIT initialization
// Sets InitializersRunFlag to 1 to indicate successful execution
__attribute__((constructor)) void init() { InitializersRunFlag = 1; }
