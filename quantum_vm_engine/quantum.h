// Quantum VM Engine: a software x86 CPU. Stage 1 covers real-mode 16-bit code.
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
    // size is the access width in bytes (1 or 2)
    std::function<uint32_t(uint16_t port, int size)> ioIn;
    std::function<void(uint16_t port, uint32_t value, int size)> ioOut;
    uint8_t rd8(uint32_t a) const { return a < ram.size() ? ram[a] : 0xFF; }
    void wr8(uint32_t a, uint8_t v) { if (a < ram.size()) ram[a] = v; }
};

class Cpu {
public:
    explicit Cpu(Bus& bus);
    void reset(uint16_t cs, uint16_t ip);
    // Runs one instruction. Returns false once the CPU has stopped (see stopReason).
    bool step();

    bool stopped = false;
    std::string stopReason;
    uint64_t steps = 0;

    uint16_t r[8] = {};     // AX CX DX BX SP BP SI DI
    uint16_t sreg[4] = {};  // ES CS SS DS
    uint16_t ip = 0;
    uint32_t flags = 0x2;

private:
    struct Operand {
        bool isReg;     // register (idx) or memory (addr)
        int idx;
        uint32_t addr;  // linear address for memory operands
        uint16_t off;   // offset inside the segment (used by LEA)
    };

    Bus& bus;
    int segOverride = -1;

    uint8_t fetch8();
    uint16_t fetch16();
    static uint32_t linear(uint16_t seg, uint16_t off) { return ((uint32_t(seg) << 4) + off) & 0xFFFFFu; }
    uint8_t rd8(uint32_t a) const { return bus.rd8(a); }
    uint16_t rd16(uint32_t a) const;
    void wr8(uint32_t a, uint8_t v) { bus.wr8(a, v); }
    void wr16(uint32_t a, uint16_t v);
    uint16_t loadW(uint32_t a, int w) const { return uint16_t(w == 8 ? rd8(a) : rd16(a)); }
    void storeW(uint32_t a, int w, uint16_t v);
    void push(uint16_t v);
    uint16_t pop();
    uint16_t dataSeg() const { return segOverride >= 0 ? sreg[segOverride] : sreg[3]; }

    uint16_t reg8(int i) const;
    void setReg8(int i, uint16_t v);
    uint16_t get(const Operand& o, int w) const;
    void set(const Operand& o, int w, uint16_t v);
    Operand modrm(uint8_t& regField);

    void setFlag(uint32_t f, bool on);
    void setSZP(uint32_t res, int w);
    uint16_t alu(int op, uint16_t a, uint16_t b, int w);
    void incDec(const Operand& o, int w, bool inc);
    uint16_t shift(int op, uint16_t value, int count, int w);
    bool condition(int cc) const;

    void interrupt(uint8_t n, uint16_t returnIp);
    void portIn(uint16_t port, int w);
    void portOut(uint16_t port, int w);
    void stop(const char* why);
    void stopUnsupported(uint16_t opIp, int code);
    bool execute(uint8_t opc, int rep, uint16_t opIp);
};
