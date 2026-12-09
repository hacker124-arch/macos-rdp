// Quantum VM Engine: real-mode x86 CPU core (stage 1).
#include "quantum.h"

#include <cstdio>

namespace {

enum Reg { AX, CX, DX, BX, SP, BP, SI, DI };
enum Sreg { ES, CS, SS, DS };
enum Flag : uint32_t { CF = 0x001, PF = 0x004, AF = 0x010, ZF = 0x040, SF = 0x080, TF = 0x100, IF = 0x200, DF = 0x400, OF = 0x800 };

uint32_t maskOf(int w) { return w == 8 ? 0xFFu : 0xFFFFu; }
uint32_t signOf(int w) { return w == 8 ? 0x80u : 0x8000u; }

bool parityEven(uint32_t v) {
    int n = 0;
    for (v &= 0xFFu; v; v &= v - 1) ++n;
    return n % 2 == 0;
}

}  // namespace

Cpu::Cpu(Bus& b) : bus(b) {}

void Cpu::reset(uint16_t cs, uint16_t startIp) {
    for (auto& x : r) x = 0;
    sreg[ES] = sreg[SS] = sreg[DS] = 0;
    sreg[CS] = cs;
    ip = startIp;
    flags = 0x2;
    stopped = false;
    stopReason.clear();
    steps = 0;
}

// ---- memory and stack -----------------------------------------------------

uint8_t Cpu::fetch8() {
    const uint8_t v = bus.rd8(linear(sreg[CS], ip));
    ip = uint16_t(ip + 1);
    return v;
}

uint16_t Cpu::fetch16() {
    const uint16_t lo = fetch8();
    const uint16_t hi = fetch8();
    return uint16_t(lo | (hi << 8));
}

uint16_t Cpu::rd16(uint32_t a) const {
    return uint16_t(bus.rd8(a) | (bus.rd8((a + 1) & 0xFFFFFu) << 8));
}

void Cpu::wr16(uint32_t a, uint16_t v) {
    bus.wr8(a, uint8_t(v));
    bus.wr8((a + 1) & 0xFFFFFu, uint8_t(v >> 8));
}

void Cpu::storeW(uint32_t a, int w, uint16_t v) {
    if (w == 8) wr8(a, uint8_t(v));
    else wr16(a, v);
}

void Cpu::push(uint16_t v) {
    r[SP] = uint16_t(r[SP] - 2);
    wr16(linear(sreg[SS], r[SP]), v);
}

uint16_t Cpu::pop() {
    const uint16_t v = rd16(linear(sreg[SS], r[SP]));
    r[SP] = uint16_t(r[SP] + 2);
    return v;
}

// ---- operands -------------------------------------------------------------

uint16_t Cpu::reg8(int i) const {
    return i < 4 ? (r[i] & 0xFFu) : ((r[i - 4] >> 8) & 0xFFu);
}

void Cpu::setReg8(int i, uint16_t v) {
    if (i < 4) r[i] = uint16_t((r[i] & 0xFF00u) | (v & 0xFFu));
    else r[i - 4] = uint16_t((r[i - 4] & 0x00FFu) | ((v & 0xFFu) << 8));
}

uint16_t Cpu::get(const Operand& o, int w) const {
    if (o.isReg) return w == 8 ? reg8(o.idx) : r[o.idx];
    return loadW(o.addr, w);
}

void Cpu::set(const Operand& o, int w, uint16_t v) {
    if (o.isReg) {
        if (w == 8) setReg8(o.idx, v);
        else r[o.idx] = v;
        return;
    }
    storeW(o.addr, w, v);
}

// Decodes a ModRM byte (plus any SIB-free displacement) and returns the operand it names.
Cpu::Operand Cpu::modrm(uint8_t& regField) {
    const uint8_t m = fetch8();
    const int mod = m >> 6;
    const int rm = m & 7;
    regField = uint8_t((m >> 3) & 7);
    if (mod == 3) return Operand{true, rm, 0, 0};

    int seg = DS;
    uint16_t base = 0;
    switch (rm) {
        case 0: base = uint16_t(r[BX] + r[SI]); break;
        case 1: base = uint16_t(r[BX] + r[DI]); break;
        case 2: base = uint16_t(r[BP] + r[SI]); seg = SS; break;
        case 3: base = uint16_t(r[BP] + r[DI]); seg = SS; break;
        case 4: base = r[SI]; break;
        case 5: base = r[DI]; break;
        case 6:
            if (mod == 0) {
                base = fetch16();  // direct address
            } else {
                base = r[BP];
                seg = SS;
            }
            break;
        default: base = r[BX]; break;
    }
    if (mod == 1) base = uint16_t(base + uint16_t(int16_t(int8_t(fetch8()))));
    else if (mod == 2) base = uint16_t(base + fetch16());
    if (segOverride >= 0) seg = segOverride;
    return Operand{false, 0, linear(sreg[seg], base), base};
}

// ---- flags and arithmetic -------------------------------------------------

void Cpu::setFlag(uint32_t f, bool on) {
    flags = on ? (flags | f) : (flags & ~f);
}

void Cpu::setSZP(uint32_t res, int w) {
    setFlag(ZF, (res & maskOf(w)) == 0);
    setFlag(SF, (res & signOf(w)) != 0);
    setFlag(PF, parityEven(res));
}

// op: 0 ADD, 1 OR, 2 ADC, 3 SBB, 4 AND, 5 SUB, 6 XOR, 7 CMP (same numbering as the opcode groups)
uint16_t Cpu::alu(int op, uint16_t a, uint16_t b, int w) {
    const uint32_t m = maskOf(w), s = signOf(w);
    const uint32_t A = a & m, B = b & m;
    uint32_t R = 0;
    switch (op) {
        case 0:
        case 2: {  // ADD, ADC
            const uint32_t c = (op == 2 && (flags & CF)) ? 1u : 0u;
            const uint32_t full = A + B + c;
            R = full & m;
            setFlag(CF, full > m);
            setFlag(OF, ((A ^ R) & (B ^ R) & s) != 0);
            setFlag(AF, ((A ^ B ^ R) & 0x10u) != 0);
            break;
        }
        case 3:
        case 5:
        case 7: {  // SBB, SUB, CMP
            const uint32_t c = (op == 3 && (flags & CF)) ? 1u : 0u;
            const uint32_t sub = B + c;
            R = (A - sub) & m;
            setFlag(CF, A < sub);
            setFlag(OF, ((A ^ B) & (A ^ R) & s) != 0);
            setFlag(AF, ((A ^ B ^ R) & 0x10u) != 0);
            break;
        }
        case 1: R = (A | B) & m; break;
        case 4: R = (A & B) & m; break;
        default: R = (A ^ B) & m; break;  // 6: XOR
    }
    if (op == 1 || op == 4 || op == 6) {
        setFlag(CF, false);
        setFlag(OF, false);
        setFlag(AF, false);
    }
    setSZP(R, w);
    return uint16_t(R);
}

void Cpu::incDec(const Operand& o, int w, bool inc) {
    const uint32_t m = maskOf(w), s = signOf(w);
    const uint32_t a = get(o, w);
    const uint32_t R = (inc ? a + 1 : a - 1) & m;
    setFlag(OF, inc ? (R == s) : (R == s - 1));
    setFlag(AF, ((a ^ R) & 0x10u) != 0);
    setSZP(R, w);  // CF is left alone
    set(o, w, uint16_t(R));
}

// op: 0 ROL, 1 ROR, 2 RCL, 3 RCR, 4 SHL, 5 SHR, 6 SHL (alias), 7 SAR
uint16_t Cpu::shift(int op, uint16_t value, int count, int w) {
    const uint32_t m = maskOf(w), s = signOf(w);
    uint32_t v = value & m;
    count &= 0x1F;
    if (count == 0) return uint16_t(v);
    switch (op) {
        case 0:  // ROL
            for (int i = 0; i < count; ++i) {
                const uint32_t top = (v & s) ? 1u : 0u;
                v = ((v << 1) | top) & m;
                setFlag(CF, top != 0);
            }
            setFlag(OF, ((v & s) != 0) != ((flags & CF) != 0));
            break;
        case 1:  // ROR
            for (int i = 0; i < count; ++i) {
                const uint32_t low = v & 1u;
                v = (v >> 1) | (low ? s : 0u);
                setFlag(CF, low != 0);
            }
            setFlag(OF, ((v & s) != 0) != ((v & (s >> 1)) != 0));
            break;
        case 2:  // RCL
            for (int i = 0; i < count; ++i) {
                const uint32_t top = (v & s) ? 1u : 0u;
                const uint32_t c = (flags & CF) ? 1u : 0u;
                v = ((v << 1) | c) & m;
                setFlag(CF, top != 0);
            }
            setFlag(OF, ((v & s) != 0) != ((flags & CF) != 0));
            break;
        case 3:  // RCR
            for (int i = 0; i < count; ++i) {
                const uint32_t low = v & 1u;
                const uint32_t c = (flags & CF) ? 1u : 0u;
                v = (v >> 1) | (c ? s : 0u);
                setFlag(CF, low != 0);
            }
            setFlag(OF, ((v & s) != 0) != ((v & (s >> 1)) != 0));
            break;
        case 4:
        case 6:  // SHL
            for (int i = 0; i < count; ++i) {
                const uint32_t top = (v & s) ? 1u : 0u;
                v = (v << 1) & m;
                setFlag(CF, top != 0);
            }
            setFlag(OF, ((v & s) != 0) != ((flags & CF) != 0));
            setSZP(v, w);
            break;
        case 5: {  // SHR
            const bool origTop = (v & s) != 0;
            for (int i = 0; i < count; ++i) {
                const uint32_t low = v & 1u;
                v >>= 1;
                setFlag(CF, low != 0);
            }
            setFlag(OF, origTop);
            setSZP(v, w);
            break;
        }
        default:  // SAR
            for (int i = 0; i < count; ++i) {
                const uint32_t low = v & 1u;
                v = ((v >> 1) | (v & s)) & m;
                setFlag(CF, low != 0);
            }
            setFlag(OF, false);
            setSZP(v, w);
            break;
    }
    return uint16_t(v);
}

bool Cpu::condition(int cc) const {
    const bool cf = (flags & CF) != 0, zf = (flags & ZF) != 0, sf = (flags & SF) != 0;
    const bool of = (flags & OF) != 0, pf = (flags & PF) != 0;
    switch (cc) {
        case 0: return of;
        case 1: return !of;
        case 2: return cf;
        case 3: return !cf;
        case 4: return zf;
        case 5: return !zf;
        case 6: return cf || zf;
        case 7: return !cf && !zf;
        case 8: return sf;
        case 9: return !sf;
        case 10: return pf;
        case 11: return !pf;
        case 12: return sf != of;
        case 13: return sf == of;
        case 14: return zf || (sf != of);
        default: return !zf && (sf == of);
    }
}

// ---- interrupts, ports, stopping -------------------------------------------

void Cpu::interrupt(uint8_t n, uint16_t returnIp) {
    push(uint16_t(flags));
    push(sreg[CS]);
    push(returnIp);
    setFlag(IF, false);
    setFlag(TF, false);
    const uint32_t vec = uint32_t(n) * 4u;
    ip = rd16(vec);
    sreg[CS] = rd16(vec + 2);
}

void Cpu::portIn(uint16_t port, int w) {
    const uint32_t v = bus.ioIn ? bus.ioIn(port, w / 8) : 0xFFFFFFFFu;
    if (w == 8) setReg8(0, uint16_t(v));
    else r[AX] = uint16_t(v);
}

void Cpu::portOut(uint16_t port, int w) {
    const uint32_t v = (w == 8) ? reg8(0) : r[AX];
    if (bus.ioOut) bus.ioOut(port, v, w / 8);
}

void Cpu::stop(const char* why) {
    stopped = true;
    stopReason = why;
}

void Cpu::stopUnsupported(uint16_t opIp, int code) {
    char buf[128];
    std::snprintf(buf, sizeof buf, "unsupported opcode %04X at %04X:%04X", unsigned(code), unsigned(sreg[CS]), unsigned(opIp));
    stop(buf);
}

// ---- instruction execution -------------------------------------------------

bool Cpu::step() {
    if (stopped) return false;
    ++steps;
    segOverride = -1;
    const uint16_t opIp = ip;
    int rep = 0;
    uint8_t opc = 0;
    for (;;) {
        opc = fetch8();
        if (opc == 0x26) segOverride = ES;
        else if (opc == 0x2E) segOverride = CS;
        else if (opc == 0x36) segOverride = SS;
        else if (opc == 0x3E) segOverride = DS;
        else if (opc == 0xF2 || opc == 0xF3) rep = opc;
        else if (opc == 0xF0) {}  // LOCK does nothing on one CPU
        else break;
    }
    if (opc == 0x66 || opc == 0x67) {
        stopUnsupported(opIp, opc);  // 32-bit operand and address sizes come in a later stage
        return false;
    }
    return execute(opc, rep, opIp);
}

bool Cpu::execute(uint8_t opc, int rep, uint16_t opIp) {
    // ADD/OR/ADC/SBB/AND/SUB/XOR/CMP in their six encodings
    if (opc < 0x40 && (opc & 7) < 6) {
        const int op = opc >> 3, form = opc & 7;
        if (form < 4) {
            const int w = (form & 1) ? 16 : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            if (form < 2) {  // E op= G
                const uint16_t res = alu(op, get(rm, w), get(g, w), w);
                if (op != 7) set(rm, w, res);
            } else {         // G op= E
                const uint16_t res = alu(op, get(g, w), get(rm, w), w);
                if (op != 7) set(g, w, res);
            }
        } else {             // accumulator op= immediate
            const int w = (form == 4) ? 8 : 16;
            const uint16_t imm = (w == 8) ? fetch8() : fetch16();
            const Operand a{true, AX, 0, 0};
            const uint16_t res = alu(op, get(a, w), imm, w);
            if (op != 7) set(a, w, res);
        }
        return true;
    }

    if (opc >= 0x40 && opc <= 0x4F) { incDec(Operand{true, opc & 7, 0, 0}, 16, opc < 0x48); return true; }
    if (opc >= 0x50 && opc <= 0x57) { push(r[opc & 7]); return true; }
    if (opc >= 0x58 && opc <= 0x5F) { const uint16_t v = pop(); r[opc & 7] = v; return true; }
    if (opc >= 0x70 && opc <= 0x7F) {
        const int8_t rel = int8_t(fetch8());
        if (condition(opc & 0xF)) ip = uint16_t(ip + rel);
        return true;
    }
    if (opc >= 0x91 && opc <= 0x97) {
        const uint16_t tmp = r[AX];
        r[AX] = r[opc & 7];
        r[opc & 7] = tmp;
        return true;
    }
    if (opc >= 0xB0 && opc <= 0xB7) { setReg8(opc & 7, fetch8()); return true; }
    if (opc >= 0xB8 && opc <= 0xBF) { r[opc & 7] = fetch16(); return true; }

    switch (opc) {
        case 0x06: push(sreg[ES]); return true;
        case 0x07: sreg[ES] = pop(); return true;
        case 0x0E: push(sreg[CS]); return true;
        case 0x16: push(sreg[SS]); return true;
        case 0x17: sreg[SS] = pop(); return true;
        case 0x1E: push(sreg[DS]); return true;
        case 0x1F: sreg[DS] = pop(); return true;

        case 0x0F: {  // two-byte opcodes
            const uint8_t op2 = fetch8();
            if (op2 >= 0x80 && op2 <= 0x8F) {  // Jcc rel16
                const int16_t rel = int16_t(fetch16());
                if (condition(op2 & 0xF)) ip = uint16_t(ip + rel);
                return true;
            }
            if (op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF) {  // MOVZX / MOVSX
                uint8_t regField = 0;
                const Operand rm = modrm(regField);
                const Operand g{true, regField, 0, 0};
                const int srcW = (op2 & 1) ? 16 : 8;
                uint16_t v = get(rm, srcW);
                if (op2 >= 0xBE && srcW == 8) v = uint16_t(int16_t(int8_t(v & 0xFF)));
                set(g, 16, v);
                return true;
            }
            stopUnsupported(opIp, 0x0F00 | op2);
            return false;
        }

        case 0x80:
        case 0x81:
        case 0x83: {  // group 1: op Eb,Ib / Ev,Iv / Ev,Ib(sign-extended)
            const int w = (opc == 0x80) ? 8 : 16;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            uint16_t imm = 0;
            if (opc == 0x80) imm = fetch8();
            else if (opc == 0x81) imm = fetch16();
            else imm = uint16_t(int16_t(int8_t(fetch8())));
            const uint16_t res = alu(regField, get(rm, w), imm, w);
            if (regField != 7) set(rm, w, res);
            return true;
        }
        case 0x84:
        case 0x85: {  // TEST Eb,Gb / Ev,Gv
            const int w = (opc == 0x85) ? 16 : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            alu(4, get(rm, w), get(g, w), w);
            return true;
        }
        case 0x86:
        case 0x87: {  // XCHG Eb,Gb / Ev,Gv
            const int w = (opc == 0x87) ? 16 : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            const uint16_t tmp = get(rm, w);
            set(rm, w, get(g, w));
            set(g, w, tmp);
            return true;
        }
        case 0x88:
        case 0x89: {  // MOV Eb,Gb / Ev,Gv
            const int w = (opc == 0x89) ? 16 : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            set(rm, w, get(g, w));
            return true;
        }
        case 0x8A:
        case 0x8B: {  // MOV Gb,Eb / Gv,Ev
            const int w = (opc == 0x8B) ? 16 : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            set(g, w, get(rm, w));
            return true;
        }
        case 0x8C: {  // MOV Ew,Sw
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            set(rm, 16, sreg[regField & 3]);
            return true;
        }
        case 0x8D: {  // LEA Gv,M
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            set(g, 16, rm.off);
            return true;
        }
        case 0x8E: {  // MOV Sw,Ew
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            sreg[regField & 3] = get(rm, 16);
            return true;
        }
        case 0x8F: {  // POP Ev
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            set(rm, 16, pop());
            return true;
        }
        case 0x90: return true;  // NOP
        case 0x98: r[AX] = uint16_t(int8_t(r[AX] & 0xFF)); return true;  // CBW
        case 0x99: r[DX] = (r[AX] & 0x8000u) ? 0xFFFF : 0; return true;  // CWD
        case 0x9A: {  // CALL far
            const uint16_t off = fetch16();
            const uint16_t seg = fetch16();
            push(sreg[CS]);
            push(ip);
            sreg[CS] = seg;
            ip = off;
            return true;
        }
        case 0x9B: return true;  // WAIT
        case 0x9C: push(uint16_t(flags)); return true;  // PUSHF
        case 0x9D: flags = pop() | 0x2u; return true;   // POPF
        case 0x9E: flags = (flags & ~0xD5u) | (reg8(4) & 0xD5u); return true;  // SAHF
        case 0x9F: setReg8(4, uint16_t((flags & 0xD5u) | 0x2u)); return true;  // LAHF

        case 0xA0:
        case 0xA1: {  // MOV AL/AX,[moffs]
            const uint16_t off = fetch16();
            const uint32_t a = linear(dataSeg(), off);
            if (opc == 0xA0) setReg8(0, rd8(a));
            else r[AX] = rd16(a);
            return true;
        }
        case 0xA2:
        case 0xA3: {  // MOV [moffs],AL/AX
            const uint16_t off = fetch16();
            const uint32_t a = linear(dataSeg(), off);
            if (opc == 0xA2) wr8(a, uint8_t(reg8(0)));
            else wr16(a, r[AX]);
            return true;
        }
        case 0xA8: alu(4, reg8(0), fetch8(), 8); return true;      // TEST AL,Ib
        case 0xA9: alu(4, r[AX], fetch16(), 16); return true;      // TEST AX,Iv

        case 0xA4: case 0xA5: case 0xA6: case 0xA7:  // MOVS, CMPS
        case 0xAA: case 0xAB: case 0xAC: case 0xAD:  // STOS, LODS
        case 0xAE: case 0xAF: {                      // SCAS
            const int w = (opc & 1) ? 16 : 8;
            const bool cmpLike = (opc == 0xA6 || opc == 0xA7 || opc == 0xAE || opc == 0xAF);
            const uint8_t kind = uint8_t(opc & 0xFE);
            const int step = (flags & DF) ? -(w / 8) : (w / 8);
            for (;;) {
                if (rep && r[CX] == 0) break;
                const uint16_t seg = dataSeg();
                if (kind == 0xA4) {  // MOVS
                    storeW(linear(sreg[ES], r[DI]), w, loadW(linear(seg, r[SI]), w));
                    r[SI] = uint16_t(r[SI] + step);
                    r[DI] = uint16_t(r[DI] + step);
                } else if (kind == 0xA6) {  // CMPS
                    alu(7, loadW(linear(seg, r[SI]), w), loadW(linear(sreg[ES], r[DI]), w), w);
                    r[SI] = uint16_t(r[SI] + step);
                    r[DI] = uint16_t(r[DI] + step);
                } else if (kind == 0xAA) {  // STOS
                    storeW(linear(sreg[ES], r[DI]), w, (w == 8) ? reg8(0) : r[AX]);
                    r[DI] = uint16_t(r[DI] + step);
                } else if (kind == 0xAC) {  // LODS
                    const uint16_t v = loadW(linear(seg, r[SI]), w);
                    if (w == 8) setReg8(0, v);
                    else r[AX] = v;
                    r[SI] = uint16_t(r[SI] + step);
                } else {  // SCAS
                    alu(7, (w == 8) ? reg8(0) : r[AX], loadW(linear(sreg[ES], r[DI]), w), w);
                    r[DI] = uint16_t(r[DI] + step);
                }
                if (!rep) break;
                r[CX] = uint16_t(r[CX] - 1);
                if (cmpLike) {
                    if (rep == 0xF3 && !(flags & ZF)) break;  // REPE stops when ZF clears
                    if (rep == 0xF2 && (flags & ZF)) break;   // REPNE stops when ZF sets
                }
            }
            return true;
        }

        case 0xC0:
        case 0xC1:
        case 0xD0:
        case 0xD1:
        case 0xD2:
        case 0xD3: {  // group 2: shifts and rotates
            const int w = (opc & 1) ? 16 : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            int count = 1;
            if (opc == 0xC0 || opc == 0xC1) count = fetch8();
            else if (opc == 0xD2 || opc == 0xD3) count = reg8(CX);  // CL
            set(rm, w, shift(regField, get(rm, w), count, w));
            return true;
        }
        case 0xC2: {  // RET imm16
            const uint16_t n = fetch16();
            ip = pop();
            r[SP] = uint16_t(r[SP] + n);
            return true;
        }
        case 0xC3: ip = pop(); return true;  // RET
        case 0xC4:
        case 0xC5: {  // LES / LDS
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            r[regField] = rd16(rm.addr);
            sreg[opc == 0xC4 ? ES : DS] = rd16((rm.addr + 2) & 0xFFFFFu);
            return true;
        }
        case 0xC6:
        case 0xC7: {  // MOV Eb,Ib / Ev,Iv
            const int w = (opc == 0xC7) ? 16 : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const uint16_t imm = (w == 8) ? fetch8() : fetch16();
            set(rm, w, imm);
            return true;
        }
        case 0xC9:  // LEAVE
            r[SP] = r[BP];
            r[BP] = pop();
            return true;
        case 0xCA: {  // RETF imm16
            const uint16_t n = fetch16();
            ip = pop();
            sreg[CS] = pop();
            r[SP] = uint16_t(r[SP] + n);
            return true;
        }
        case 0xCB:  // RETF
            ip = pop();
            sreg[CS] = pop();
            return true;
        case 0xCC: interrupt(3, ip); return true;               // INT3
        case 0xCD: interrupt(fetch8(), ip); return true;        // INT imm8
        case 0xCE: if (flags & OF) interrupt(4, ip); return true;  // INTO
        case 0xCF:  // IRET
            ip = pop();
            sreg[CS] = pop();
            flags = pop() | 0x2u;
            return true;

        case 0xD4: {  // AAM
            const uint8_t base = fetch8();
            if (base == 0) {
                interrupt(0, opIp);
                return true;
            }
            const uint8_t al = uint8_t(reg8(0));
            setReg8(4, al / base);
            setReg8(0, al % base);
            setSZP(al % base, 8);
            return true;
        }
        case 0xD5: {  // AAD
            const uint8_t base = fetch8();
            const uint8_t v = uint8_t(reg8(4) * base + reg8(0));
            setReg8(0, v);
            setReg8(4, 0);
            setSZP(v, 8);
            return true;
        }
        case 0xD7:  // XLAT
            setReg8(0, rd8(linear(dataSeg(), uint16_t(r[BX] + reg8(0)))));
            return true;

        case 0xE0:
        case 0xE1:
        case 0xE2:
        case 0xE3: {  // LOOPNE, LOOPE, LOOP, JCXZ
            const int8_t rel = int8_t(fetch8());
            bool take = false;
            if (opc == 0xE3) {
                take = (r[CX] == 0);
            } else {
                r[CX] = uint16_t(r[CX] - 1);
                take = (r[CX] != 0);
                if (opc == 0xE0) take = take && !(flags & ZF);
                else if (opc == 0xE1) take = take && (flags & ZF);
            }
            if (take) ip = uint16_t(ip + rel);
            return true;
        }
        case 0xE4: portIn(fetch8(), 8); return true;     // IN AL,Ib
        case 0xE5: portIn(fetch8(), 16); return true;    // IN AX,Ib
        case 0xE6: portOut(fetch8(), 8); return true;    // OUT Ib,AL
        case 0xE7: portOut(fetch8(), 16); return true;   // OUT Ib,AX
        case 0xE8: {  // CALL rel16
            const uint16_t rel = fetch16();
            push(ip);
            ip = uint16_t(ip + rel);
            return true;
        }
        case 0xE9: {  // JMP rel16
            const uint16_t rel = fetch16();
            ip = uint16_t(ip + rel);
            return true;
        }
        case 0xEA: {  // JMP far
            const uint16_t off = fetch16();
            const uint16_t seg = fetch16();
            ip = off;
            sreg[CS] = seg;
            return true;
        }
        case 0xEB: {  // JMP rel8
            const int8_t rel = int8_t(fetch8());
            ip = uint16_t(ip + rel);
            return true;
        }
        case 0xEC: portIn(r[DX], 8); return true;
        case 0xED: portIn(r[DX], 16); return true;
        case 0xEE: portOut(r[DX], 8); return true;
        case 0xEF: portOut(r[DX], 16); return true;

        case 0xF4:  // HLT: no interrupt source exists yet in this stage
            stop("HLT executed");
            return false;
        case 0xF5: setFlag(CF, !(flags & CF)); return true;  // CMC
        case 0xF6:
        case 0xF7: {  // group 3
            const int w = (opc == 0xF7) ? 16 : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const uint32_t m = maskOf(w);
            switch (regField) {
                case 0:
                case 1: {  // TEST Eb,Ib / Ev,Iv
                    const uint16_t imm = (w == 8) ? fetch8() : fetch16();
                    alu(4, get(rm, w), imm, w);
                    return true;
                }
                case 2:  // NOT
                    set(rm, w, uint16_t(~get(rm, w) & m));
                    return true;
                case 3: {  // NEG
                    const uint16_t v = get(rm, w);
                    set(rm, w, alu(5, 0, v, w));
                    return true;
                }
                case 4:    // MUL
                case 5: {  // IMUL
                    const uint16_t v = get(rm, w);
                    if (w == 8) {
                        if (regField == 4) {
                            const uint32_t p = uint32_t(reg8(0)) * v;
                            r[AX] = uint16_t(p);
                            setFlag(CF, (p & 0xFF00u) != 0);
                            setFlag(OF, (p & 0xFF00u) != 0);
                        } else {
                            const int32_t p = int32_t(int8_t(reg8(0))) * int32_t(int8_t(v));
                            r[AX] = uint16_t(p);
                            const bool ov = p != int32_t(int8_t(p));
                            setFlag(CF, ov);
                            setFlag(OF, ov);
                        }
                    } else {
                        if (regField == 4) {
                            const uint32_t p = uint32_t(r[AX]) * v;
                            r[AX] = uint16_t(p);
                            r[DX] = uint16_t(p >> 16);
                            setFlag(CF, r[DX] != 0);
                            setFlag(OF, r[DX] != 0);
                        } else {
                            const int32_t p = int32_t(int16_t(r[AX])) * int32_t(int16_t(v));
                            r[AX] = uint16_t(p);
                            r[DX] = uint16_t(uint32_t(p) >> 16);
                            const bool ov = p != int32_t(int16_t(p));
                            setFlag(CF, ov);
                            setFlag(OF, ov);
                        }
                    }
                    return true;
                }
                default: {  // 6: DIV, 7: IDIV
                    const uint16_t d = get(rm, w);
                    if (d == 0) {
                        interrupt(0, opIp);
                        return true;
                    }
                    if (w == 8) {
                        if (regField == 6) {
                            const uint32_t n = r[AX];
                            const uint32_t q = n / d, rem = n % d;
                            if (q > 0xFF) { interrupt(0, opIp); return true; }
                            r[AX] = uint16_t((rem << 8) | q);
                        } else {
                            const int64_t n = int16_t(r[AX]);
                            const int64_t dv = int8_t(d);
                            const int64_t q = n / dv, rem = n % dv;
                            if (q < -128 || q > 127) { interrupt(0, opIp); return true; }
                            r[AX] = uint16_t((uint8_t(rem) << 8) | uint8_t(q));
                        }
                    } else {
                        if (regField == 6) {
                            const uint32_t n = (uint32_t(r[DX]) << 16) | r[AX];
                            const uint32_t q = n / d, rem = n % d;
                            if (q > 0xFFFF) { interrupt(0, opIp); return true; }
                            r[AX] = uint16_t(q);
                            r[DX] = uint16_t(rem);
                        } else {
                            const int64_t n = int32_t((uint32_t(r[DX]) << 16) | r[AX]);
                            const int64_t dv = int16_t(d);
                            const int64_t q = n / dv, rem = n % dv;
                            if (q < -32768 || q > 32767) { interrupt(0, opIp); return true; }
                            r[AX] = uint16_t(q);
                            r[DX] = uint16_t(rem);
                        }
                    }
                    return true;
                }
            }
        }
        case 0xF8: setFlag(CF, false); return true;  // CLC
        case 0xF9: setFlag(CF, true); return true;   // STC
        case 0xFA: setFlag(IF, false); return true;  // CLI
        case 0xFB: setFlag(IF, true); return true;   // STI
        case 0xFC: setFlag(DF, false); return true;  // CLD
        case 0xFD: setFlag(DF, true); return true;   // STD
        case 0xFE: {  // group 4: INC Eb / DEC Eb
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            if (regField == 0) { incDec(rm, 8, true); return true; }
            if (regField == 1) { incDec(rm, 8, false); return true; }
            break;
        }
        case 0xFF: {  // group 5
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            switch (regField) {
                case 0: incDec(rm, 16, true); return true;
                case 1: incDec(rm, 16, false); return true;
                case 2: {  // CALL near Ev
                    const uint16_t target = get(rm, 16);
                    push(ip);
                    ip = target;
                    return true;
                }
                case 3: {  // CALL far Mp
                    const uint16_t off = rd16(rm.addr);
                    const uint16_t seg = rd16((rm.addr + 2) & 0xFFFFFu);
                    push(sreg[CS]);
                    push(ip);
                    sreg[CS] = seg;
                    ip = off;
                    return true;
                }
                case 4: ip = get(rm, 16); return true;  // JMP near Ev
                case 5: {                               // JMP far Mp
                    const uint16_t off = rd16(rm.addr);
                    const uint16_t seg = rd16((rm.addr + 2) & 0xFFFFFu);
                    ip = off;
                    sreg[CS] = seg;
                    return true;
                }
                case 6: push(get(rm, 16)); return true;  // PUSH Ev
                default: break;
            }
            break;
        }
        default: break;
    }
    stopUnsupported(opIp, opc);
    return false;
}
