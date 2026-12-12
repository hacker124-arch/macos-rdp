// Quantum VM Engine: a software x86 CPU.
// Stage 2 widens registers and addresses to 32 bits. Real mode (the default) keeps the 16-bit
// behaviour of stage 1. The 0x66 and 0x67 prefixes switch operand and address size per instruction.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Physical memory and I/O ports as the CPU sees them.
struct Bus {
    explicit Bus(size_t bytes) : ram(bytes, 0) {}
    std::vector<uint8_t> ram;
    // size is the access width in bytes (1, 2 or 4)
    std::function<uint32_t(uint16_t port, int size)> ioIn;
    std::function<void(uint16_t port, uint32_t value, int size)> ioOut;
    uint8_t rd8(uint32_t a) const { return a < ram.size() ? ram[a] : 0xFF; }
    void wr8(uint32_t a, uint8_t v) { if (a < ram.size()) ram[a] = v; }
};

enum RegIdx { AX, CX, DX, BX, SP, BP, SI, DI };
enum SregIdx { ES, CS, SS, DS };

class Cpu {
public:
    explicit Cpu(Bus& bus);
    void reset(uint16_t cs, uint16_t ip);
    // Runs one instruction. Returns false once the CPU has stopped (see stopReason).
    bool step();

    bool stopped = false;
    std::string stopReason;
    uint64_t steps = 0;

    uint32_t r[8] = {};     // EAX ECX EDX EBX ESP EBP ESI EDI (the 16-bit names use the low half)
    uint16_t sreg[4] = {};  // ES CS SS DS
    uint32_t ip = 0;        // EIP (IP when the code is 16-bit)
    uint32_t flags = 0x2;

    // Default sizes for the code: real mode is 16-bit (both false). Protected mode sets them from CS.D.
    bool defOp32 = false;
    bool defAd32 = false;
    // Address mask: real mode wraps at 1 MB (A20 off, as in stage 1). Protected mode will widen it.
    uint32_t addrMask = 0xFFFFF;

private:
    struct Operand {
        bool isReg;     // register (idx) or memory (addr)
        int idx;
        uint32_t addr; // linear address for memory operands
        uint32_t off;  // offset inside the segment (used by LEA)
    };

    Bus& bus;
    uint32_t segBase[4] = {};  // linear base of ES CS SS DS (selector times 16 in real mode)
    uint32_t gdtBase = 0;
    uint32_t gdtLimit = 0;
    uint32_t cr0 = 0;
    int segOverride = -1;
    bool op32 = false;  // operand size of the current instruction
    bool ad32 = false;  // address size of the current instruction

    uint8_t fetch8();
    uint16_t fetch16();
    uint32_t fetch32();
    uint32_t fetchImm(int w);
    uint32_t codeMask() const { return defAd32 ? 0xFFFFFFFFu : 0xFFFFu; }
    uint32_t lin(int seg, uint32_t off) const { return (segBase[seg] + off) & addrMask; }
    void setSreg(int idx, uint16_t sel);
    uint32_t rdN(uint32_t a, int w) const;
    void wrN(uint32_t a, int w, uint32_t v);
    uint32_t stackMask() const { return defAd32 ? 0xFFFFFFFFu : 0xFFFFu; }
    uint32_t getSP() const { return r[SP] & stackMask(); }
    void setSP(uint32_t v) { r[SP] = (r[SP] & ~stackMask()) | (v & stackMask()); }
    void push(uint32_t v, int w);
    uint32_t pop(int w);
    int ow() const { return op32 ? 32 : 16; }
    uint32_t addrMaskNow() const { return ad32 ? 0xFFFFFFFFu : 0xFFFFu; }
    uint32_t addrReg(int i) const { return r[i] & addrMaskNow(); }
    void setAddrReg(int i, uint32_t v);
    int dataSeg() const { return segOverride >= 0 ? segOverride : int(DS); }

    uint32_t reg8(int i) const;
    void setReg8(int i, uint32_t v);
    uint32_t getReg(int i, int w) const;
    void setReg(int i, int w, uint32_t v);
    uint32_t get(const Operand& o, int w) const;
    void set(const Operand& o, int w, uint32_t v);
    Operand modrm(uint8_t& regField);
    Operand modrm16(int mod, int rm);
    Operand modrm32(int mod, int rm);

    void setFlag(uint32_t f, bool on);
    void setSZP(uint32_t res, int w);
    uint32_t alu(int op, uint32_t a, uint32_t b, int w);
    void incDec(const Operand& o, int w, bool inc);
    uint32_t shift(int op, uint32_t value, int count, int w);
    bool condition(int cc) const;
    void popFlags(uint32_t v);

    void interrupt(uint8_t n, uint32_t returnIp);
    void portIn(uint16_t port, int w);
    void portOut(uint16_t port, int w);
    void stop(const char* why);
    void stopUnsupported(uint32_t opIp, int code);
    bool execute(uint8_t opc, int rep, uint32_t opIp);
};
