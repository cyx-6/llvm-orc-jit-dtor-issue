#!/bin/bash
#===----------------------------------------------------------------------===#
# runner_from_ll.sh - Build and run the JIT test using LLVM IR input
#
# This script tests the JIT with LLVM IR (.ll file) input.
# In this mode, GenericLLVMIRPlatformSupport is used, which correctly
# handles both .init_array (constructors) and .fini_array (destructors).
#
# Expected result: TEST PASSES (both constructor and destructor run)
#===----------------------------------------------------------------------===#

set -e

echo "=== Building runner for LLVM IR mode ==="
echo "Using GenericLLVMIRPlatformSupport (default, no special platform setup)"
echo ""

# Build the runner without FROM_OBJ_FILE define
# This uses the default LLJITBuilder().create() path
clang++ runner.cc -o runner_from_ll.out \
    $(llvm-config --cxxflags --ldflags --system-libs --libs core orcjit native)

echo "=== Running test with src.ll ==="
echo "Loading LLVM IR and testing init/deinit..."
echo ""

# Run the test - this should succeed (exit code 0)
./runner_from_ll.out

echo ""
echo "=== SUCCESS: Both constructor and destructor executed correctly ==="
