// Quantum VM Engine: command-line runner.
//   quantum_vm_engine <image.bin> [loadAddr=0x7C00] [maxSteps=10000000]
// The image is copied to loadAddr and run with CS=0, IP=loadAddr.
// Port 0x501 (byte write) ends the run with that exit code. Port 0xE9 prints a character.
#include "quantum.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: quantum_vm_engine <image.bin> [loadAddr=0x7C00] [maxSteps=10000000]\n");
        return 2;
    }
    std::ifstream file(argv[1], std::ios::binary);
    if (!file) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    const std::vector<uint8_t> image((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    const unsigned long load = argc >= 3 ? std::strtoul(argv[2], nullptr, 0) : 0x7C00ul;
    const uint64_t maxSteps = argc >= 4 ? std::strtoull(argv[3], nullptr, 0) : 10000000ull;
    if (load > 0xFFFFul || load + image.size() > (1ul << 20)) {
        std::fprintf(stderr, "image does not fit at load address 0x%lX\n", load);
        return 2;
    }

    Bus bus(size_t(1) << 20);  // 1 MB: the real-mode address space
    std::memcpy(bus.ram.data() + load, image.data(), image.size());

    Cpu cpu(bus);
    int exitCode = -1;
    bus.ioOut = [&](uint16_t port, uint32_t value, int) {
        if (port == 0xE9) {
            std::putchar(int(value & 0xFF));
        } else if (port == 0x501) {
            exitCode = int(value & 0xFF);
            cpu.stopped = true;
        }
    };
    bus.ioIn = [](uint16_t, int size) -> uint32_t { return size == 1 ? 0xFFu : 0xFFFFu; };

    cpu.reset(0, uint16_t(load));
    while (!cpu.stopped && cpu.steps < maxSteps) cpu.step();

    if (exitCode >= 0) {
        std::printf("\n[exit %d] after %" PRIu64 " steps\n", exitCode, cpu.steps);
        return exitCode;
    }
    if (cpu.stopped) {
        std::printf("\n[stopped] %s after %" PRIu64 " steps\n", cpu.stopReason.c_str(), cpu.steps);
        return 3;
    }
    std::printf("\n[step limit] after %" PRIu64 " steps\n", cpu.steps);
    return 5;
}
