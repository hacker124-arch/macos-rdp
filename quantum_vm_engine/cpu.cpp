// Quantum VM Engine: x86 CPU core (stage 2: 32-bit registers and addresses; real mode is the default).
#include "quantum.h"

#include <cstdio>

namespace {

enum Flag : uint32_t { CF = 0x001, PF = 0x004, AF = 0x010, ZF = 0x040, SF = 0x080, TF = 0x100, IF = 0x200, DF = 0x400, OF = 0x800 };

uint32_t maskOf(int w) { return w == 8 ? 0xFFu : (w == 16 ? 0xFFFFu : 0xFFFFFFFFu); }
uint32_t signOf(int w) { return w == 8 ? 0x80u : (w == 16 ? 0x8000u : 0x80000000u); }

bool parityEven(uint32_t v) {
    int n = 0;
    for (v &= 0xFFu; v; v &= v - 1) ++n;
    return n % 2 == 0;
}

}  // namespace

Cpu::Cpu(Bus& b) : bus(b) {}

void Cpu::reset(uint16_t cs, uint16_t startIp) {
    for (auto& x : r) x = 0;
    cr0 = 0;  // real mode first, so the code segment loads as real mode
    gdtBase = gdtLimit = 0;
    addrMask = 0xFFFFFu;
    defOp32 = defAd32 = false;
    sreg[ES] = sreg[SS] = sreg[DS] = 0;
    segBase[ES] = segBase[SS] = segBase[DS] = 0;
    setSreg(CS, cs);
    ip = startIp;
    flags = 0x2;
    stopped = false;
    stopReason.clear();
    steps = 0;
}

// ---- memory and stack -----------------------------------------------------

uint8_t Cpu::fetch8() {
    const uint8_t v = bus.rd8(lin(CS, ip));
    ip = (ip + 1) & codeMask();
    return v;
}

uint16_t Cpu::fetch16() {
    const uint16_t lo = fetch8();
    const uint16_t hi = fetch8();
    return uint16_t(lo | (hi << 8));
}

uint32_t Cpu::fetch32() {
    const uint32_t lo = fetch16();
    const uint32_t hi = fetch16();
    return lo | (hi << 16);
}

uint32_t Cpu::fetchImm(int w) {
    if (w == 8) return fetch8();
    if (w == 16) return fetch16();
    return fetch32();
}

uint32_t Cpu::rdN(uint32_t a, int w) const {
    uint32_t v = 0;
    for (int i = 0; i < w / 8; ++i) v |= uint32_t(bus.rd8((a + uint32_t(i)) & addrMask)) << (8 * i);
    return v;
}

void Cpu::wrN(uint32_t a, int w, uint32_t v) {
    for (int i = 0; i < w / 8; ++i) bus.wr8((a + uint32_t(i)) & addrMask, uint8_t(v >> (8 * i)));
}

// Loads a segment register. Real mode: base = selector * 16. Protected mode: base comes from the GDT descriptor.
void Cpu::setSreg(int idx, uint16_t sel) {
    sreg[idx] = sel;
    if (!(cr0 & 1u)) {
        segBase[idx] = uint32_t(sel) << 4;
        if (idx == CS) defOp32 = defAd32 = false;
        return;
    }
    uint32_t base = 0;
    bool big = false;
    const uint32_t off = sel & 0xFFF8u;
    if (off != 0) {  // a null selector is allowed and has base 0
        if (off + 7 > gdtLimit) {
            stop("segment selector is outside the GDT");
            return;
        }
        const uint32_t d = gdtBase + off;
        base = uint32_t(bus.rd8(d + 2)) | (uint32_t(bus.rd8(d + 3)) << 8) |
               (uint32_t(bus.rd8(d + 4)) << 16) | (uint32_t(bus.rd8(d + 7)) << 24);
        big = (bus.rd8(d + 6) & 0x40u) != 0;
    }
    segBase[idx] = base;
    if (idx == CS) defOp32 = defAd32 = big;
}

void Cpu::push(uint32_t v, int w) {
    setSP(getSP() - uint32_t(w / 8));
    wrN(lin(SS, getSP()), w, v);
}

uint32_t Cpu::pop(int w) {
    const uint32_t v = rdN(lin(SS, getSP()), w);
    setSP(getSP() + uint32_t(w / 8));
    return v;
}

// ---- operands -------------------------------------------------------------

uint32_t Cpu::reg8(int i) const {
    return i < 4 ? (r[i] & 0xFFu) : ((r[i - 4] >> 8) & 0xFFu);
}

void Cpu::setReg8(int i, uint32_t v) {
    if (i < 4) r[i] = (r[i] & 0xFFFFFF00u) | (v & 0xFFu);
    else r[i - 4] = (r[i - 4] & 0xFFFF00FFu) | ((v & 0xFFu) << 8);
}

uint32_t Cpu::getReg(int i, int w) const {
    if (w == 8) return reg8(i);
    if (w == 16) return r[i] & 0xFFFFu;
    return r[i];
}

void Cpu::setReg(int i, int w, uint32_t v) {
    if (w == 8) setReg8(i, v);
    else if (w == 16) r[i] = (r[i] & 0xFFFF0000u) | (v & 0xFFFFu);
    else r[i] = v;
}

void Cpu::setAddrReg(int i, uint32_t v) {
    setReg(i, ad32 ? 32 : 16, v);
}

uint32_t Cpu::get(const Operand& o, int w) const {
    if (o.isReg) return getReg(o.idx, w);
    return rdN(o.addr, w);
}

void Cpu::set(const Operand& o, int w, uint32_t v) {
    if (o.isReg) setReg(o.idx, w, v);
    else wrN(o.addr, w, v);
}

// Decodes a ModRM byte (and its SIB and displacement bytes) and returns the operand it names.
Cpu::Operand Cpu::modrm(uint8_t& regField) {
    const uint8_t m = fetch8();
    const int mod = m >> 6;
    const int rm = m & 7;
    regField = uint8_t((m >> 3) & 7);
    if (mod == 3) return Operand{true, rm, 0, 0};
    return ad32 ? modrm32(mod, rm) : modrm16(mod, rm);
}

Cpu::Operand Cpu::modrm16(int mod, int rm) {
    int seg = DS;
    uint32_t base = 0;
    const uint32_t bx = r[BX] & 0xFFFFu, bp = r[BP] & 0xFFFFu;
    const uint32_t si = r[SI] & 0xFFFFu, di = r[DI] & 0xFFFFu;
    switch (rm) {
        case 0: base = bx + si; break;
        case 1: base = bx + di; break;
        case 2: base = bp + si; seg = SS; break;
        case 3: base = bp + di; seg = SS; break;
        case 4: base = si; break;
        case 5: base = di; break;
        case 6:
            if (mod == 0) {
                base = fetch16();  // direct address
            } else {
                base = bp;
                seg = SS;
            }
            break;
        default: base = bx; break;
    }
    if (mod == 1) base += uint32_t(int32_t(int8_t(fetch8())));
    else if (mod == 2) base += fetch16();
    base &= 0xFFFFu;
    if (segOverride >= 0) seg = segOverride;
    return Operand{false, 0, lin(seg, base), base};
}

Cpu::Operand Cpu::modrm32(int mod, int rm) {
    int seg = DS;
    uint32_t ea = 0;
    if (rm == 4) {  // a SIB byte follows
        const uint8_t sib = fetch8();
        const int scale = sib >> 6, idx = (sib >> 3) & 7, bas = sib & 7;
        if (idx != 4) ea += r[idx] << scale;
        if (bas == 5 && mod == 0) {
            ea += fetch32();  // no base register, only a 32-bit displacement
        } else {
            ea += r[bas];
            if (bas == 4 || bas == 5) seg = SS;  // ESP or EBP base
        }
    } else if (rm == 5 && mod == 0) {
        ea += fetch32();  // direct address
    } else {
        ea += r[rm];
        if (rm == 5) seg = SS;  // EBP base
    }
    if (mod == 1) ea += uint32_t(int32_t(int8_t(fetch8())));
    else if (mod == 2) ea += fetch32();
    if (segOverride >= 0) seg = segOverride;
    return Operand{false, 0, lin(seg, ea), ea};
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
uint32_t Cpu::alu(int op, uint32_t a, uint32_t b, int w) {
    const uint32_t m = maskOf(w), s = signOf(w);
    const uint32_t A = a & m, B = b & m;
    uint32_t R = 0;
    switch (op) {
        case 0:
        case 2: {  // ADD, ADC
            const uint64_t c = (op == 2 && (flags & CF)) ? 1u : 0u;
            const uint64_t full = uint64_t(A) + B + c;
            R = uint32_t(full) & m;
            setFlag(CF, full > m);
            setFlag(OF, ((A ^ R) & (B ^ R) & s) != 0);
            setFlag(AF, ((A ^ B ^ R) & 0x10u) != 0);
            break;
        }
        case 3:
        case 5:
        case 7: {  // SBB, SUB, CMP
            const uint64_t c = (op == 3 && (flags & CF)) ? 1u : 0u;
            const uint64_t sub = uint64_t(B) + c;
            R = uint32_t(uint64_t(A) - sub) & m;
            setFlag(CF, uint64_t(A) < sub);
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
    return R;
}

void Cpu::incDec(const Operand& o, int w, bool inc) {
    const uint32_t m = maskOf(w), s = signOf(w);
    const uint32_t a = get(o, w);
    const uint32_t R = (inc ? a + 1 : a - 1) & m;
    setFlag(OF, inc ? (R == s) : (R == s - 1));
    setFlag(AF, ((a ^ R) & 0x10u) != 0);
    setSZP(R, w);  // CF is left alone
    set(o, w, R);
}

// op: 0 ROL, 1 ROR, 2 RCL, 3 RCR, 4 SHL, 5 SHR, 6 SHL (alias), 7 SAR
uint32_t Cpu::shift(int op, uint32_t value, int count, int w) {
    const uint32_t m = maskOf(w), s = signOf(w);
    uint32_t v = value & m;
    count &= 0x1F;
    if (count == 0) return v;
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
    return v;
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

// POPF and IRET: in 16-bit code only the low word of the flags changes.
void Cpu::popFlags(uint32_t v) {
    flags = op32 ? (v | 0x2u) : ((flags & 0xFFFF0000u) | (v & 0xFFFFu) | 0x2u);
}

// ---- interrupts, ports, stopping -------------------------------------------

void Cpu::interrupt(uint8_t n, uint32_t returnIp) {
    push(flags & 0xFFFFu, 16);
    push(sreg[CS], 16);
    push(returnIp & 0xFFFFu, 16);
    setFlag(IF, false);
    setFlag(TF, false);
    const uint32_t vec = uint32_t(n) * 4u;
    ip = rdN(vec, 16);
    setSreg(CS, uint16_t(rdN(vec + 2, 16)));
}

void Cpu::portIn(uint16_t port, int w) {
    const uint32_t v = bus.ioIn ? bus.ioIn(port, w / 8) : 0xFFFFFFFFu;
    setReg(AX, w, v);
}

void Cpu::portOut(uint16_t port, int w) {
    const uint32_t v = getReg(AX, w);
    if (bus.ioOut) bus.ioOut(port, v, w / 8);
}

void Cpu::stop(const char* why) {
    stopped = true;
    stopReason = why;
}

void Cpu::stopUnsupported(uint32_t opIp, int code) {
    char buf[128];
    std::snprintf(buf, sizeof buf, "unsupported opcode %04X at %04X:%08X", unsigned(code), unsigned(sreg[CS]), unsigned(opIp));
    stop(buf);
}

// ---- instruction execution -------------------------------------------------

bool Cpu::step() {
    if (stopped) return false;
    ++steps;
    segOverride = -1;
    const uint32_t opIp = ip;
    int rep = 0;
    bool p66 = false, p67 = false;
    uint8_t opc = 0;
    for (;;) {
        opc = fetch8();
        if (opc == 0x26) segOverride = ES;
        else if (opc == 0x2E) segOverride = CS;
        else if (opc == 0x36) segOverride = SS;
        else if (opc == 0x3E) segOverride = DS;
        else if (opc == 0xF2 || opc == 0xF3) rep = opc;
        else if (opc == 0x66) p66 = true;
        else if (opc == 0x67) p67 = true;
        else if (opc == 0xF0) {}  // LOCK does nothing on one CPU
        else break;
    }
    op32 = defOp32 != p66;
    ad32 = defAd32 != p67;
    return execute(opc, rep, opIp);
}

bool Cpu::execute(uint8_t opc, int rep, uint32_t opIp) {
    // ADD/OR/ADC/SBB/AND/SUB/XOR/CMP in their six encodings
    if (opc < 0x40 && (opc & 7) < 6) {
        const int op = opc >> 3, form = opc & 7;
        if (form < 4) {
            const int w = (form & 1) ? ow() : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            if (form < 2) {  // E op= G
                const uint32_t res = alu(op, get(rm, w), get(g, w), w);
                if (op != 7) set(rm, w, res);
            } else {         // G op= E
                const uint32_t res = alu(op, get(g, w), get(rm, w), w);
                if (op != 7) set(g, w, res);
            }
        } else {             // accumulator op= immediate
            const int w = (form == 4) ? 8 : ow();
            const uint32_t imm = fetchImm(w);
            const Operand a{true, AX, 0, 0};
            const uint32_t res = alu(op, get(a, w), imm, w);
            if (op != 7) set(a, w, res);
        }
        return true;
    }

    if (opc >= 0x40 && opc <= 0x4F) { incDec(Operand{true, opc & 7, 0, 0}, ow(), opc < 0x48); return true; }
    if (opc >= 0x50 && opc <= 0x57) { push(getReg(opc & 7, ow()), ow()); return true; }
    if (opc >= 0x58 && opc <= 0x5F) { const uint32_t v = pop(ow()); setReg(opc & 7, ow(), v); return true; }
    if (opc >= 0x70 && opc <= 0x7F) {
        const int8_t rel = int8_t(fetch8());
        if (condition(opc & 0xF)) ip = (ip + uint32_t(int32_t(rel))) & codeMask();
        return true;
    }
    if (opc >= 0x91 && opc <= 0x97) {
        const int w = ow();
        const uint32_t tmp = getReg(AX, w);
        setReg(AX, w, getReg(opc & 7, w));
        setReg(opc & 7, w, tmp);
        return true;
    }
    if (opc >= 0xB0 && opc <= 0xB7) { setReg8(opc & 7, fetch8()); return true; }
    if (opc >= 0xB8 && opc <= 0xBF) { setReg(opc & 7, ow(), fetchImm(ow())); return true; }

    switch (opc) {
        case 0x06: push(sreg[ES], ow()); return true;
        case 0x07: setSreg(ES, uint16_t(pop(ow()))); return true;
        case 0x0E: push(sreg[CS], ow()); return true;
        case 0x16: push(sreg[SS], ow()); return true;
        case 0x17: setSreg(SS, uint16_t(pop(ow()))); return true;
        case 0x1E: push(sreg[DS], ow()); return true;
        case 0x1F: setSreg(DS, uint16_t(pop(ow()))); return true;

        case 0x0F: {  // two-byte opcodes
            const uint8_t op2 = fetch8();
            if (op2 >= 0x80 && op2 <= 0x8F) {  // Jcc rel16 / rel32
                const uint32_t rel = op32 ? fetch32() : fetch16();
                if (condition(op2 & 0xF)) ip = (ip + rel) & codeMask();
                return true;
            }
            if (op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF) {  // MOVZX / MOVSX
                uint8_t regField = 0;
                const Operand rm = modrm(regField);
                const Operand g{true, regField, 0, 0};
                const int srcW = (op2 & 1) ? 16 : 8;
                uint32_t v = get(rm, srcW);
                if (op2 >= 0xBE) v = srcW == 8 ? uint32_t(int32_t(int8_t(v))) : uint32_t(int32_t(int16_t(v)));
                set(g, ow(), v);
                return true;
            }
            if (op2 == 0x01) {  // group 7: only LGDT is implemented
                uint8_t rf = 0;
                const Operand rm = modrm(rf);
                if (rf == 2 && !rm.isReg) {
                    gdtLimit = rdN(rm.addr, 16);
                    const uint32_t base = rdN(rm.addr + 2, 32);
                    gdtBase = op32 ? base : (base & 0xFFFFFFu);  // 16-bit operand size: 24-bit base
                    return true;
                }
                stopUnsupported(opIp, 0x0F01);
                return false;
            }
            if (op2 == 0x20 || op2 == 0x22) {  // MOV r32,CR0 / MOV CR0,r32
                const uint8_t m = fetch8();
                const int reg = (m >> 3) & 7, rm = m & 7;
                if ((m >> 6) != 3 || reg != 0) {
                    stopUnsupported(opIp, 0x0F00 | op2);
                    return false;
                }
                if (op2 == 0x20) {
                    r[rm] = cr0;
                    return true;
                }
                const uint32_t v = r[rm];
                if (v & 0x80000000u) {
                    stop("paging (CR0.PG) is not implemented yet");
                    return false;
                }
                cr0 = v;
                addrMask = (v & 1u) ? 0xFFFFFFFFu : 0xFFFFFu;  // protected mode sees all 32 address bits
                return true;
            }
            stopUnsupported(opIp, 0x0F00 | op2);
            return false;
        }

        case 0x80:
        case 0x81:
        case 0x83: {  // group 1: op Eb,Ib / Ev,Iv / Ev,Ib(sign-extended)
            const int w = (opc == 0x80) ? 8 : ow();
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            uint32_t imm = 0;
            if (opc == 0x80) imm = fetch8();
            else if (opc == 0x81) imm = fetchImm(w);
            else imm = uint32_t(int32_t(int8_t(fetch8())));
            const uint32_t res = alu(regField, get(rm, w), imm, w);
            if (regField != 7) set(rm, w, res);
            return true;
        }
        case 0x84:
        case 0x85: {  // TEST Eb,Gb / Ev,Gv
            const int w = (opc == 0x85) ? ow() : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            alu(4, get(rm, w), get(g, w), w);
            return true;
        }
        case 0x86:
        case 0x87: {  // XCHG Eb,Gb / Ev,Gv
            const int w = (opc == 0x87) ? ow() : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            const uint32_t tmp = get(rm, w);
            set(rm, w, get(g, w));
            set(g, w, tmp);
            return true;
        }
        case 0x88:
        case 0x89: {  // MOV Eb,Gb / Ev,Gv
            const int w = (opc == 0x89) ? ow() : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            set(rm, w, get(g, w));
            return true;
        }
        case 0x8A:
        case 0x8B: {  // MOV Gb,Eb / Gv,Ev
            const int w = (opc == 0x8B) ? ow() : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            set(g, w, get(rm, w));
            return true;
        }
        case 0x8C: {  // MOV Ew,Sw (a register destination takes the operand size)
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            set(rm, rm.isReg ? ow() : 16, sreg[regField & 3]);
            return true;
        }
        case 0x8D: {  // LEA Gv,M
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const Operand g{true, regField, 0, 0};
            set(g, ow(), rm.off);
            return true;
        }
        case 0x8E: {  // MOV Sw,Ew
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            setSreg(regField & 3, uint16_t(get(rm, 16)));
            return true;
        }
        case 0x8F: {  // POP Ev
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            set(rm, ow(), pop(ow()));
            return true;
        }
        case 0x90: return true;  // NOP
        case 0x98:  // CBW / CWDE
            if (op32) setReg(AX, 32, uint32_t(int32_t(int16_t(r[AX] & 0xFFFFu))));
            else setReg(AX, 16, uint32_t(int32_t(int8_t(r[AX] & 0xFFu))));
            return true;
        case 0x99: {  // CWD / CDQ
            const int w = ow();
            const bool neg = (r[AX] & signOf(w)) != 0;
            setReg(DX, w, neg ? maskOf(w) : 0u);
            return true;
        }
        case 0x9A: {  // CALL far ptr16:16 (or ptr16:32)
            const uint32_t off = op32 ? fetch32() : fetch16();
            const uint16_t seg = fetch16();
            push(sreg[CS], ow());
            push(ip, ow());
            setSreg(CS, seg);
            ip = off & codeMask();
            return true;
        }
        case 0x9B: return true;  // WAIT
        case 0x9C: push(flags, ow()); return true;  // PUSHF
        case 0x9D: popFlags(pop(ow())); return true;  // POPF
        case 0x9E: flags = (flags & ~0xD5u) | (reg8(4) & 0xD5u); return true;  // SAHF
        case 0x9F: setReg8(4, (flags & 0xD5u) | 0x2u); return true;           // LAHF

        case 0xA0:
        case 0xA1: {  // MOV AL/AX/EAX,[moffs]
            const uint32_t off = ad32 ? fetch32() : fetch16();
            const int w = (opc == 0xA0) ? 8 : ow();
            setReg(AX, w, rdN(lin(dataSeg(), off), w));
            return true;
        }
        case 0xA2:
        case 0xA3: {  // MOV [moffs],AL/AX/EAX
            const uint32_t off = ad32 ? fetch32() : fetch16();
            const int w = (opc == 0xA2) ? 8 : ow();
            wrN(lin(dataSeg(), off), w, getReg(AX, w));
            return true;
        }
        case 0xA8: alu(4, reg8(0), fetch8(), 8); return true;             // TEST AL,Ib
        case 0xA9: alu(4, getReg(AX, ow()), fetchImm(ow()), ow()); return true;  // TEST AX,Iv

        case 0xA4: case 0xA5: case 0xA6: case 0xA7:  // MOVS, CMPS
        case 0xAA: case 0xAB: case 0xAC: case 0xAD:  // STOS, LODS
        case 0xAE: case 0xAF: {                      // SCAS
            const int w = (opc & 1) ? ow() : 8;
            const bool cmpLike = (opc == 0xA6 || opc == 0xA7 || opc == 0xAE || opc == 0xAF);
            const uint8_t kind = uint8_t(opc & 0xFE);
            const uint32_t n = uint32_t(w / 8);
            const uint32_t step = (flags & DF) ? (0u - n) : n;
            for (;;) {
                if (rep && addrReg(CX) == 0) break;
                const int seg = dataSeg();
                if (kind == 0xA4) {  // MOVS
                    wrN(lin(ES, addrReg(DI)), w, rdN(lin(seg, addrReg(SI)), w));
                    setAddrReg(SI, addrReg(SI) + step);
                    setAddrReg(DI, addrReg(DI) + step);
                } else if (kind == 0xA6) {  // CMPS
                    alu(7, rdN(lin(seg, addrReg(SI)), w), rdN(lin(ES, addrReg(DI)), w), w);
                    setAddrReg(SI, addrReg(SI) + step);
                    setAddrReg(DI, addrReg(DI) + step);
                } else if (kind == 0xAA) {  // STOS
                    wrN(lin(ES, addrReg(DI)), w, getReg(AX, w));
                    setAddrReg(DI, addrReg(DI) + step);
                } else if (kind == 0xAC) {  // LODS
                    setReg(AX, w, rdN(lin(seg, addrReg(SI)), w));
                    setAddrReg(SI, addrReg(SI) + step);
                } else {  // SCAS
                    alu(7, getReg(AX, w), rdN(lin(ES, addrReg(DI)), w), w);
                    setAddrReg(DI, addrReg(DI) + step);
                }
                if (!rep) break;
                setAddrReg(CX, addrReg(CX) - 1);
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
            const int w = (opc & 1) ? ow() : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            int count = 1;
            if (opc == 0xC0 || opc == 0xC1) count = fetch8();
            else if (opc == 0xD2 || opc == 0xD3) count = int(reg8(CX));  // CL
            set(rm, w, shift(regField, get(rm, w), count, w));
            return true;
        }
        case 0xC2: {  // RET imm16
            const uint16_t n = fetch16();
            ip = pop(ow()) & codeMask();
            setSP(getSP() + n);
            return true;
        }
        case 0xC3: ip = pop(ow()) & codeMask(); return true;  // RET
        case 0xC4:
        case 0xC5: {  // LES / LDS
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            setReg(regField, ow(), rdN(rm.addr, ow()));
            setSreg(opc == 0xC4 ? ES : DS, uint16_t(rdN(rm.addr + uint32_t(ow() / 8), 16)));
            return true;
        }
        case 0xC6:
        case 0xC7: {  // MOV Eb,Ib / Ev,Iv
            const int w = (opc == 0xC7) ? ow() : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            set(rm, w, fetchImm(w));
            return true;
        }
        case 0xC9: {  // LEAVE
            setSP(r[BP]);
            const uint32_t v = pop(ow());
            setReg(BP, ow(), v);
            return true;
        }
        case 0xCA: {  // RETF imm16
            const uint16_t n = fetch16();
            ip = pop(ow()) & codeMask();
            setSreg(CS, uint16_t(pop(ow())));
            setSP(getSP() + n);
            return true;
        }
        case 0xCB:  // RETF
            ip = pop(ow()) & codeMask();
            setSreg(CS, uint16_t(pop(ow())));
            return true;
        case 0xCC: interrupt(3, ip); return true;               // INT3
        case 0xCD: interrupt(fetch8(), ip); return true;        // INT imm8
        case 0xCE: if (flags & OF) interrupt(4, ip); return true;  // INTO
        case 0xCF:  // IRET
            ip = pop(ow()) & codeMask();
            setSreg(CS, uint16_t(pop(ow())));
            popFlags(pop(ow()));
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
        case 0xD7: {  // XLAT
            const uint32_t off = (addrReg(BX) + reg8(0)) & addrMaskNow();
            setReg8(0, rdN(lin(dataSeg(), off), 8));
            return true;
        }

        case 0xE0:
        case 0xE1:
        case 0xE2:
        case 0xE3: {  // LOOPNE, LOOPE, LOOP, JCXZ
            const int8_t rel = int8_t(fetch8());
            bool take = false;
            if (opc == 0xE3) {
                take = (addrReg(CX) == 0);
            } else {
                setAddrReg(CX, addrReg(CX) - 1);
                take = (addrReg(CX) != 0);
                if (opc == 0xE0) take = take && !(flags & ZF);
                else if (opc == 0xE1) take = take && (flags & ZF);
            }
            if (take) ip = (ip + uint32_t(int32_t(rel))) & codeMask();
            return true;
        }
        case 0xE4: portIn(fetch8(), 8); return true;             // IN AL,Ib
        case 0xE5: portIn(fetch8(), ow()); return true;          // IN AX/EAX,Ib
        case 0xE6: portOut(fetch8(), 8); return true;            // OUT Ib,AL
        case 0xE7: portOut(fetch8(), ow()); return true;         // OUT Ib,AX/EAX
        case 0xE8: {  // CALL rel16 / rel32
            const uint32_t rel = op32 ? fetch32() : fetch16();
            push(ip, ow());
            ip = (ip + rel) & codeMask();
            return true;
        }
        case 0xE9: {  // JMP rel16 / rel32
            const uint32_t rel = op32 ? fetch32() : fetch16();
            ip = (ip + rel) & codeMask();
            return true;
        }
        case 0xEA: {  // JMP far ptr16:16 (or ptr16:32)
            const uint32_t off = op32 ? fetch32() : fetch16();
            const uint16_t seg = fetch16();
            ip = off & codeMask();
            setSreg(CS, seg);
            return true;
        }
        case 0xEB: {  // JMP rel8
            const int8_t rel = int8_t(fetch8());
            ip = (ip + uint32_t(int32_t(rel))) & codeMask();
            return true;
        }
        case 0xEC: portIn(uint16_t(r[DX]), 8); return true;
        case 0xED: portIn(uint16_t(r[DX]), ow()); return true;
        case 0xEE: portOut(uint16_t(r[DX]), 8); return true;
        case 0xEF: portOut(uint16_t(r[DX]), ow()); return true;

        case 0xF4:  // HLT: no interrupt source exists yet in this stage
            stop("HLT executed");
            return false;
        case 0xF5: setFlag(CF, !(flags & CF)); return true;  // CMC
        case 0xF6:
        case 0xF7: {  // group 3
            const int w = (opc == 0xF7) ? ow() : 8;
            uint8_t regField = 0;
            const Operand rm = modrm(regField);
            const uint32_t m = maskOf(w);
            switch (regField) {
                case 0:
                case 1: {  // TEST Eb,Ib / Ev,Iv
                    const uint32_t imm = fetchImm(w);
                    alu(4, get(rm, w), imm, w);
                    return true;
                }
                case 2:  // NOT
                    set(rm, w, ~get(rm, w) & m);
                    return true;
                case 3: {  // NEG
                    const uint32_t v = get(rm, w);
                    set(rm, w, alu(5, 0, v, w));
                    return true;
                }
                case 4:    // MUL
                case 5: {  // IMUL
                    const uint32_t v = get(rm, w);
                    if (w == 8) {
                        if (regField == 4) {
                            const uint32_t p = reg8(0) * v;
                            setReg(AX, 16, p);
                            setFlag(CF, (p & 0xFF00u) != 0);
                            setFlag(OF, (p & 0xFF00u) != 0);
                        } else {
                            const int32_t p = int32_t(int8_t(reg8(0))) * int32_t(int8_t(v));
                            setReg(AX, 16, uint32_t(p));
                            const bool ov = p != int32_t(int8_t(p));
                            setFlag(CF, ov);
                            setFlag(OF, ov);
                        }
                    } else if (w == 16) {
                        if (regField == 4) {
                            const uint32_t p = (r[AX] & 0xFFFFu) * v;
                            setReg(AX, 16, p);
                            setReg(DX, 16, p >> 16);
                            setFlag(CF, (p >> 16) != 0);
                            setFlag(OF, (p >> 16) != 0);
                        } else {
                            const int32_t p = int32_t(int16_t(r[AX] & 0xFFFFu)) * int32_t(int16_t(v));
                            setReg(AX, 16, uint32_t(p));
                            setReg(DX, 16, uint32_t(p) >> 16);
                            const bool ov = p != int32_t(int16_t(p));
                            setFlag(CF, ov);
                            setFlag(OF, ov);
                        }
                    } else {
                        if (regField == 4) {
                            const uint64_t p = uint64_t(r[AX]) * v;
                            r[AX] = uint32_t(p);
                            r[DX] = uint32_t(p >> 32);
                            setFlag(CF, (p >> 32) != 0);
                            setFlag(OF, (p >> 32) != 0);
                        } else {
                            const int64_t p = int64_t(int32_t(r[AX])) * int64_t(int32_t(v));
                            r[AX] = uint32_t(p);
                            r[DX] = uint32_t(uint64_t(p) >> 32);
                            const bool ov = p != int64_t(int32_t(p));
                            setFlag(CF, ov);
                            setFlag(OF, ov);
                        }
                    }
                    return true;
                }
                default: {  // 6: DIV, 7: IDIV
                    const uint32_t d = get(rm, w);
                    if (d == 0) {
                        interrupt(0, opIp);
                        return true;
                    }
                    if (w == 8) {
                        if (regField == 6) {
                            const uint32_t n = r[AX] & 0xFFFFu;
                            const uint32_t q = n / d, rem = n % d;
                            if (q > 0xFF) { interrupt(0, opIp); return true; }
                            setReg(AX, 16, (rem << 8) | q);
                        } else {
                            const int64_t n = int16_t(r[AX] & 0xFFFFu);
                            const int64_t dv = int8_t(d);
                            const int64_t q = n / dv, rem = n % dv;
                            if (q < -128 || q > 127) { interrupt(0, opIp); return true; }
                            setReg(AX, 16, (uint32_t(uint8_t(rem)) << 8) | uint8_t(q));
                        }
                    } else if (w == 16) {
                        if (regField == 6) {
                            const uint32_t n = ((r[DX] & 0xFFFFu) << 16) | (r[AX] & 0xFFFFu);
                            const uint32_t q = n / d, rem = n % d;
                            if (q > 0xFFFF) { interrupt(0, opIp); return true; }
                            setReg(AX, 16, q);
                            setReg(DX, 16, rem);
                        } else {
                            const int64_t n = int32_t(((r[DX] & 0xFFFFu) << 16) | (r[AX] & 0xFFFFu));
                            const int64_t dv = int16_t(d);
                            const int64_t q = n / dv, rem = n % dv;
                            if (q < -32768 || q > 32767) { interrupt(0, opIp); return true; }
                            setReg(AX, 16, uint32_t(q));
                            setReg(DX, 16, uint32_t(rem));
                        }
                    } else {
                        if (regField == 6) {
                            const uint64_t n = (uint64_t(r[DX]) << 32) | r[AX];
                            const uint64_t q = n / d, rem = n % d;
                            if (q > 0xFFFFFFFFull) { interrupt(0, opIp); return true; }
                            r[AX] = uint32_t(q);
                            r[DX] = uint32_t(rem);
                        } else {
                            const int64_t n = int64_t((uint64_t(r[DX]) << 32) | r[AX]);
                            const int64_t dv = int32_t(d);
                            if (n == INT64_MIN && dv == -1) { interrupt(0, opIp); return true; }
                            const int64_t q = n / dv, rem = n % dv;
                            if (q < INT32_MIN || q > INT32_MAX) { interrupt(0, opIp); return true; }
                            r[AX] = uint32_t(q);
                            r[DX] = uint32_t(rem);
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
            const int w = ow();
            switch (regField) {
                case 0: incDec(rm, w, true); return true;
                case 1: incDec(rm, w, false); return true;
                case 2: {  // CALL near Ev
                    const uint32_t target = get(rm, w);
                    push(ip, w);
                    ip = target & codeMask();
                    return true;
                }
                case 3: {  // CALL far Mp
                    const uint32_t off = rdN(rm.addr, w);
                    const uint16_t seg = uint16_t(rdN(rm.addr + uint32_t(w / 8), 16));
                    push(sreg[CS], w);
                    push(ip, w);
                    setSreg(CS, seg);
                    ip = off & codeMask();
                    return true;
                }
                case 4: ip = get(rm, w) & codeMask(); return true;  // JMP near Ev
                case 5: {                                           // JMP far Mp
                    const uint32_t off = rdN(rm.addr, w);
                    const uint16_t seg = uint16_t(rdN(rm.addr + uint32_t(w / 8), 16));
                    ip = off & codeMask();
                    setSreg(CS, seg);
                    return true;
                }
                case 6: push(get(rm, w), w); return true;  // PUSH Ev
                default: break;
            }
            break;
        }
        default: break;
    }
    stopUnsupported(opIp, opc);
    return false;
}
