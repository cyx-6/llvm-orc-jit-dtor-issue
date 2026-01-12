#!/bin/bash
#===----------------------------------------------------------------------===#
# prepare.sh - Compile test source to LLVM IR and object file
#
# This script prepares the test inputs for the JIT runner:
#   1. src.ll - LLVM IR (textual representation)
#   2. src.o  - Native ELF object file
#
# The two formats allow testing both code paths in the JIT:
#   - Loading IR via addIRModule() uses GenericLLVMIRPlatformSupport
#   - Loading .o via addObjectFile() uses ELFNixPlatform
#===----------------------------------------------------------------------===#

set -e

echo "=== Compiling src.cc to LLVM IR (src.ll) ==="
# Generate human-readable LLVM IR
# The -S flag produces assembly-like output, -emit-llvm makes it LLVM IR
clang++ -S -emit-llvm src.cc -o src.ll
echo "Generated: src.ll"

echo ""
echo "=== Compiling LLVM IR to native object file (src.o) ==="
# Compile the IR to a native ELF object file
# This creates .init_array and .fini_array sections from the
# __attribute__((constructor)) and __attribute__((destructor)) functions
clang++ -c src.ll -o src.o
echo "Generated: src.o"

echo ""
echo "=== Preparation complete ==="
echo "You can now run:"
echo "  bash runner_from_ll.sh   # Test with LLVM IR (should pass)"
echo "  bash runner_from_obj.sh  # Test with object file (will fail - this is the bug)"
