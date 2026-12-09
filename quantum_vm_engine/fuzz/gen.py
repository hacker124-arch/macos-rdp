# Generates a random real-mode test program. It runs a sequence of register operations,
# logging the registers after each one and the flags after the flag-setting ones.
# Then it prints the log as hex on port 0xE9. Usage: gen.py <seed> <ops> > prog.asm
import random, sys

seed, nops = int(sys.argv[1]), int(sys.argv[2])
rnd = random.Random(seed)

W16 = ['ax', 'cx', 'dx', 'bx', 'si', 'di']
R8 = ['al', 'cl', 'dl', 'bl', 'ah', 'ch', 'dh', 'bh']
LOG = 0x4000
SCRATCH = 0x8000  # data at 0x4000 (log) and 0x8000 (scratch); the program itself starts at 0x1000
ARITH = 0x8D5  # CF PF AF ZF SF OF
LOGIC = 0x8C5  # CF PF ZF SF OF (AF is undefined for logic)

out = []
log = []          # (address, width, mask or None) entries, in order
what = []         # the instruction text that produced each log entry
cur = ['init']
slot = [LOG]

def emit(line):
    out.append('    ' + line)
    cur[0] = line

def snapshot():
    for reg in W16:
        emit(f'mov [{slot[0]}], {reg}')
        log.append((slot[0], 2, None))
        what.append(cur[0])
        slot[0] += 2

def flags_log(mask):
    emit(f'pushf')
    emit(f'pop word [{slot[0]}]')
    log.append((slot[0], 2, mask))
    what.append(cur[0])
    slot[0] += 2

out.append('bits 16')
out.append('org 0x1000')
out.append('start:')
assert nops <= 300, 'program too long for the data areas'
out.append('    cli')
out.append('    xor ax, ax')
out.append('    mov ds, ax')
out.append('    mov es, ax')
out.append('    mov ss, ax')
out.append('    mov sp, 0x7000')
out.append('    cld')
for reg in W16:
    emit(f'mov {reg}, {rnd.randrange(0x10000)}')
snapshot()

for i in range(nops):
    kind = rnd.random()
    if kind < 0.30:      # ALU reg, reg / reg, imm (8 and 16 bit)
        op = rnd.choice(['add', 'adc', 'sub', 'sbb', 'cmp'])
        if rnd.random() < 0.5:
            a, b = rnd.choice(W16), rnd.choice(W16)
            if rnd.random() < 0.5:
                emit(f'{op} {a}, {b}')
            else:
                emit(f'{op} {a}, {rnd.randrange(0x10000)}')
        else:
            a = rnd.choice(R8)
            if rnd.random() < 0.5:
                emit(f'{op} {a}, {rnd.choice(R8)}')
            else:
                emit(f'{op} {a}, {rnd.randrange(256)}')
        flags_log(ARITH)
    elif kind < 0.40:    # logic
        op = rnd.choice(['and', 'or', 'xor', 'test'])
        a = rnd.choice(W16)
        if rnd.random() < 0.5:
            emit(f'{op} {a}, {rnd.choice(W16)}')
        else:
            emit(f'{op} {a}, {rnd.randrange(0x10000)}')
        flags_log(LOGIC)
    elif kind < 0.46:    # inc / dec / neg / not
        op = rnd.choice(['inc', 'dec', 'neg', 'not'])
        if rnd.random() < 0.5:
            emit(f'{op} {rnd.choice(W16)}')
            mask = None if op == 'not' else ARITH
        else:
            emit(f'{op} {rnd.choice(R8)}')
            mask = None if op == 'not' else ARITH
        if mask is not None:
            flags_log(mask)
    elif kind < 0.56:    # shifts and rotates (registers only)
        op = rnd.choice(['shl', 'shr', 'sar', 'rol', 'ror', 'rcl', 'rcr'])
        if rnd.random() < 0.5:
            emit(f'{op} {rnd.choice(W16)}, {rnd.randrange(1, 32)}')
        else:
            emit(f'mov cl, {rnd.randrange(0, 40)}')
            emit(f'{op} {rnd.choice(W16)}, cl')
    elif kind < 0.62:    # multiply (registers only, flags undefined except CF/OF)
        if rnd.random() < 0.5:
            emit(f'{rnd.choice(["mul", "imul"])} {rnd.choice(["cl", "dl", "bl", "ch"])}')
        else:
            emit(f'{rnd.choice(["mul", "imul"])} {rnd.choice(["cx", "dx", "bx", "si"])}')
    elif kind < 0.70:    # divide, with operands chosen so that it cannot fault
        choice = rnd.randrange(4)
        if choice == 0:
            emit('xor dx, dx')
            emit(f'mov cx, {rnd.randrange(0x10000)}')
            emit('or cx, 1')
            emit('div cx')
        elif choice == 1:
            emit('mov ah, 0')
            emit(f'mov bl, {rnd.randrange(256)}')
            emit('or bl, 1')
            emit('div bl')
        elif choice == 2:
            emit('cwd')
            emit(f'mov bx, {rnd.randrange(1, 0x8000)}')
            emit('idiv bx')
        else:
            emit('cbw')
            emit(f'mov bl, {rnd.randrange(1, 128)}')
            emit('idiv bl')
        # AX, DX and BX/CX change; the snapshot below records them
    elif kind < 0.78:    # moves and exchanges
        choice = rnd.randrange(4)
        if choice == 0:
            emit(f'mov {rnd.choice(W16)}, {rnd.choice(W16)}')
        elif choice == 1:
            emit(f'xchg {rnd.choice(W16)}, {rnd.choice(W16)}')
        elif choice == 2:
            emit(f'mov [{SCRATCH + 2 * rnd.randrange(16)}], {rnd.choice(W16)}')
        else:
            emit(f'mov {rnd.choice(W16)}, [{SCRATCH + 2 * rnd.randrange(16)}]')
    elif kind < 0.84:    # sign / zero extension and flags transfer
        choice = rnd.randrange(3)
        if choice == 0:
            emit('cbw')
        elif choice == 1:
            emit('cwd')
        else:
            emit('sahf')
    else:                # shifted-in flags test: set flags with CMP, read them back
        emit(f'cmp {rnd.choice(W16)}, {rnd.randrange(0x10000)}')
        flags_log(ARITH)
    snapshot()

# print the log as hex
total = sum(2 for _ in log)  # placeholder, real length computed below
length = slot[0] - LOG
out.append(f'    mov si, {LOG}')
out.append(f'    mov cx, {length}')
out.append('.hex:')
out.append('    lodsb')
out.append('    mov bl, al')
out.append('    shr al, 4')
out.append('    call nib')
out.append('    mov al, bl')
out.append('    and al, 0x0F')
out.append('    call nib')
out.append('    loop .hex')
out.append('    mov dx, 0x501')
out.append('    xor al, al')
out.append('    out dx, al')
out.append('    hlt')
out.append('nib:')
out.append('    cmp al, 10')
out.append('    jb .d')
out.append('    add al, 7')
out.append('.d:')
out.append("    add al, '0'")
out.append('    out 0xE9, al')
out.append('    ret')
print('\n'.join(out))

# the masks for the Python side, one line per flag entry: address mask
import json
with open(f'/home/claude/macos-rdp/quantum_vm_engine/fuzz/meta_{seed}.json', 'w') as f:
    json.dump({'length': length, 'log': log, 'what': what}, f)
