#!/bin/sh
# Builds the engine. Linux: ./build.sh   Windows (MinGW g++): sh build.sh exe
set -e
cd "$(dirname "$0")"
if [ "$1" = "exe" ]; then
    g++ -std=c++17 -O2 -Wall -Wextra -static -o QuantumVMEngine.exe main.cpp cpu.cpp
    echo "built QuantumVMEngine.exe"
else
    g++ -std=c++17 -O2 -Wall -Wextra -o quantum_vm_engine main.cpp cpu.cpp
    echo "built quantum_vm_engine"
fi
