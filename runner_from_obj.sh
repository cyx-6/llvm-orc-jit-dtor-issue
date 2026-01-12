#!/bin/bash
#===----------------------------------------------------------------------===#
# runner_from_obj.sh - Build and run the JIT test using object file input
#
# This script tests the JIT with native object file (.o) input.
# In this mode, ELFNixPlatform is used (via ExecutorNativePlatform),
# which requires the ORC runtime library (liborc_rt).
#
# THE BUG: ELFNixPlatform correctly runs .init_array (constructors),
# but FAILS to run .fini_array (destructors) during deinitialize().
#
# Expected result: TEST FAILS with assertion "Deinitializers did not run"
#===----------------------------------------------------------------------===#

set -e

echo "=== Building runner for object file mode ==="
echo "Using ELFNixPlatform (via ExecutorNativePlatform with liborc_rt)"
echo ""

# Step 1: Find the ORC runtime library (liborc_rt*.a)
# The library is typically in the clang resource directory
search_dir=$(clang++ -print-runtime-dir)
echo "Searching for liborc_rt*.a in: ${search_dir%/*}"

liborc_rt_path=$(find ${search_dir%/*} -name 'liborc_rt*.a' 2>/dev/null | head -1)

if [ -z "$liborc_rt_path" ]; then
    echo "ERROR: Could not find liborc_rt*.a"
    echo "Make sure you have a complete LLVM/Clang installation with compiler-rt"
    exit 1
fi

echo "Found ORC runtime at: $liborc_rt_path"
echo ""

# Step 2: Build the runner with FROM_OBJ_FILE defined
# This enables the ELFNixPlatform code path with ExecutorNativePlatform
echo "=== Compiling runner with -DFROM_OBJ_FILE ==="
clang++ runner.cc -o runner_from_obj.out \
    -DFROM_OBJ_FILE \
    -DLIBORC_RT_PATH=\"${liborc_rt_path}\" \
    $(llvm-config --cxxflags --ldflags --system-libs --libs core orcjit native)

echo ""
echo "=== Running test with src.o ==="
echo "Loading object file and testing init/deinit..."
echo ""
echo "NOTE: This test is expected to FAIL due to the .fini_array bug"
echo ""

# Run the test - this will fail with assertion error
./runner_from_obj.out
