Quantum VM Engine - stage 1: real-mode x86 CPU core
====================================================

What this stage is
  A software 16-bit x86 (real mode) CPU written from scratch in C++17.
  No QEMU, no hypervisor, no third-party emulator code.
  It is stage 1 of the engine. Protected mode, paging, interrupts from devices,
  OVMF firmware and the display are NOT in this stage yet.

Files
  quantum.h        Bus (memory and ports) and the Cpu class
  cpu.cpp          instruction decoding and execution
  main.cpp         command-line runner
  build.sh         builds the engine (Linux: ./build.sh, Windows: sh build.sh exe)
  run_tests.sh     assembles tests/*.asm with NASM and runs them
  tests/core.asm   ~80 checks of flags, arithmetic, shifts, mul/div, memory, strings,
                   loops, calls, software interrupts, BCD adjust
  fuzz/gen.py      random program generator
  fuzz/compare.py  runs random programs on this engine and on the older qvm_soft
                   engine and compares the registers and the defined flags

Running a program
  quantum_vm_engine <image.bin> [loadAddr=0x7C00] [maxSteps=10000000]
  The image is copied to loadAddr and runs with CS=0, IP=loadAddr.
  Port 0x501 (byte write) ends the run with that exit code.
  Port 0xE9 prints one character.
  Exit codes: the program's code, 3 = stopped on an error (message printed),
  5 = step limit reached.

Supported instructions (stage 1)
  ADD ADC SUB SBB AND OR XOR CMP TEST, INC DEC NEG NOT, MUL IMUL DIV IDIV,
  shifts and rotates (SHL SHR SAR ROL ROR RCL RCR), MOV XCHG LEA, PUSH POP,
  PUSHF POPF SAHF LAHF, CBW CWD, MOVS CMPS STOS LODS SCAS with REP/REPE/REPNE,
  JMP CALL RET (near and far), Jcc (short and near), LOOP LOOPE LOOPNE JCXZ,
  INT INT3 INTO IRET, IN OUT, HLT, flag instructions, AAM AAD XLAT, LEAVE,
  MOVZX MOVSX, segment-register MOV, PUSH/POP of segment registers.
  Not yet: 32-bit operand or address size (66/67 prefixes stop the run),
  protected mode, the 0F-prefixed SSE and system instructions, x87 floating point,
  DAA DAS AAA AAS, PUSHA POPA, ENTER, BOUND.

Test results (this build)
  tests/core.asm: passes.
  fuzz campaign: 2000 random programs of 300 operations each (600,000 operations),
  compared register by register and on the flags the Intel manual defines. 0 mismatches.
  Note: the reference engine is the older qvm_soft engine, also written by us. The
  campaign shows the two engines agree; it does not prove agreement with real hardware.
  No QEMU or real CPU was available to check against.
  To rerun the campaign, build qvm_soft from the older source and edit OLD in fuzz/compare.py.

Building on Windows
  MinGW g++ (with -static, so no extra DLLs are needed):
    sh build.sh exe
  This makes QuantumVMEngine.exe. Stage 1 has not been built or run on Windows yet.

Stage 2 (32-bit operands and addresses)
---------------------------------------
- Registers and addresses are 32 bits. Real mode still defaults to 16-bit, so stage 1 programs behave as before.
- 0x66 switches the operand size and 0x67 switches the address size for one instruction.
- tests/wide.asm checks the 32-bit forms (arithmetic, multiply and divide, extensions, addressing with SIB, push/pop, string copy).
- Fuzz comparison against the older engine: 2000 programs x 300 operations, 0 mismatches (fuzz/campaign32.log).
- Not yet: protected mode, paging, interrupts from devices, 64-bit mode.

Stage 2, step 3 (protected mode)
--------------------------------
- LGDT, MOV CR0 and MOV r32,CR0 are implemented. Setting CR0.PE switches segment loads to GDT descriptors (base and D bit).
- tests/protected.asm enters protected mode, runs 32-bit code, and checks a 32-bit store.
- Not yet: paging (CR0.PG stops the run), privilege checks, segment limits, interrupts in protected mode, 64-bit mode.
