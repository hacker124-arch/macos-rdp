#!/bin/sh
# Assembles every tests/*.asm with NASM and runs it. A test passes when the exit code is 0
# and "CORE OK" (or the test's own pass text) appears in the output.
cd "$(dirname "$0")"
ENGINE=./quantum_vm_engine
mkdir -p bin
fails=0
for src in tests/*.asm; do
    name=$(basename "$src" .asm)
    nasm -f bin -o "bin/$name.bin" "$src"
    out=$("$ENGINE" "bin/$name.bin")
    rc=$?
    if [ $rc -eq 0 ] && echo "$out" | grep -q "CORE OK"; then
        echo "PASS $name"
    else
        echo "FAIL $name (exit $rc)"
        fails=$((fails + 1))
    fi
done
echo "failed tests: $fails"
exit $fails
