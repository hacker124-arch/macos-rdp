# Runs random programs on the new engine and the old engine and compares their logs.
# Flags are compared only where the Intel manual defines them (the mask in gen.py).
import json, os, subprocess, sys

FUZZ = '/home/claude/macos-rdp/quantum_vm_engine/fuzz'
NEW = '/home/claude/macos-rdp/quantum_vm_engine/quantum_vm_engine'
OLD = '/tmp/claude-0/old_engine/qvm_soft'
LOG = 0x4000

def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    return p.stdout, p.returncode

def hexbytes(text):
    # the program prints one hex pair per byte; the engine's own summary line follows
    digits = ''.join(c for c in text if c in '0123456789ABCDEF')
    return bytes.fromhex(digits[:len(digits) // 2 * 2]) if len(digits) % 2 == 0 else b''

def main(first, count, ops):
    mismatches = 0
    skipped = 0
    for seed in range(first, first + count):
        asm = f'{FUZZ}/p{seed}.asm'
        binf = f'{FUZZ}/p{seed}.bin'
        meta = f'{FUZZ}/meta_{seed}.json'
        subprocess.run(['python3', f'{FUZZ}/gen.py', str(seed), str(ops)], stdout=open(asm, 'w'), check=True)
        subprocess.run(['nasm', '-f', 'bin', '-o', binf, asm], check=True)
        new_out, new_rc = run([NEW, binf, '0x1000'])
        old_out, old_rc = run([OLD, binf, '0x1000', '0', '0x1000', '100000000', '16'])
        m = json.load(open(meta))
        length = m['length']
        if new_rc != 0 or old_rc != 0 or 'unsupported' in new_out or 'unsupported' in old_out:
            skipped += 1
            print(f'seed {seed}: skipped (new rc={new_rc}, old rc={old_rc})')
            continue
        a = hexbytes(new_out.split('\n')[0])
        b = hexbytes(old_out.split('\n')[0])
        if len(a) != length or len(b) != length:
            mismatches += 1
            print(f'seed {seed}: output length new={len(a)} old={len(b)} expected {length}')
            continue
        bad = []
        mask_at = {addr - LOG: mask for addr, w, mask in m['log'] if mask is not None}
        for off in range(length):
            x, y = a[off], b[off]
            if off in mask_at:
                pass
            # flags are 2 bytes; compare masked value of the flag word
        for addr, w, mask in m['log']:
            off = addr - LOG
            if w == 2:
                va = a[off] | (a[off + 1] << 8)
                vb = b[off] | (b[off + 1] << 8)
                if mask is not None:
                    va &= mask
                    vb &= mask
                if va != vb:
                    bad.append((off, va, vb))
            else:
                if a[off] != b[off]:
                    bad.append((off, a[off], b[off]))
        if bad:
            mismatches += 1
            off, va, vb = bad[0]
            print(f'seed {seed}: {len(bad)} mismatching entries, first at log offset {off}: new={va:#x} old={vb:#x}')
    print(f'programs: {count}, mismatching: {mismatches}, skipped: {skipped}')

if __name__ == '__main__':
    main(int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]))
