// SPDX-License-Identifier: GPL-3.0-or-later
#include <nxrecomp/ctx.h>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" const NxModule nxmod_synthetic;
extern "C" const uint32_t nxmod_synthetic_abi;

static_assert(sizeof(void *) == 8 && std::endian::native == std::endian::little);
static_assert(sizeof(V128) == 16 && alignof(V128) == 16);
static_assert(sizeof(Ctx) == 880 && alignof(Ctx) == 16);
static_assert(offsetof(Ctx, v) == 256 && offsetof(Ctx, fpcr) == 784);
static_assert(offsetof(Ctx, ex_addr) == 816 && offsetof(Ctx, in_import) == 856);

struct alignas(16) Memory {
    uint32_t input[4], output[4];
    float fp_input, fp_output;
    uint64_t padding;
    uint64_t pair[2];
    uint64_t atomic;
};
static_assert(offsetof(Memory, pair) == 48 && offsetof(Memory, atomic) == 64);

extern "C" void guest_trap(const char *what, uint64_t addr) {
    std::fprintf(stderr, "guest trap: %s at %llx\n", what, (unsigned long long)addr);
    std::abort();
}
extern "C" void guest_unimpl(uint64_t pc, uint32_t insn, const char *what) {
    std::fprintf(stderr, "untranslated instruction %08x: ", insn);
    guest_trap(what, pc);
}
extern "C" void stx_diag(Ctx *, uint64_t a, uint64_t, uint64_t, uint64_t, int) {
    guest_trap("unexpected exclusive-store failure", a);
}
extern "C" void call_indirect(Ctx *c, uint64_t addr) {
    for (int i = 0; i < nxmod_synthetic.nfns; ++i) {
        if (nxmod_synthetic.fns[i].addr == addr) {
            nxmod_synthetic.fns[i].fn(c);
            return;
        }
    }
    guest_trap("unresolved synthetic function", addr);
}

int main() {
    if (nxmod_synthetic_abi != NXRECOMP_ABI_VERSION) {
        std::fputs("generated-code ABI mismatch\n", stderr);
        return 1;
    }
    Memory mem{{0, 1, 0xfffffffeu, 42}, {}, 3.25f, 0, 0, {11, 22}, 31};
    Ctx c{};
    c.x[0] = reinterpret_cast<uintptr_t>(&mem);
    c.x[2] = 0x10100;
    c.ex_addr = ~0ull;
    call_indirect(&c, 0x10000);
    const uint32_t expected[] = {3, 4, 1, 45};
    if (c.x[1] != 14 || c.x[6] != 0 || c.x[9] != 31 ||
        std::memcmp(mem.output, expected, sizeof(expected)) ||
        mem.fp_output != 6.5f || mem.pair[0] != 12 || mem.pair[1] != 24 ||
        mem.atomic != 36 || c.ex_addr != ~0ull) {
        std::fputs("lifted calls/SIMD/FP/atomics result mismatch\n", stderr);
        return 1;
    }
    std::puts("PASS: synthetic lifted calls, SIMD, FP, 128-bit exclusives and LSE");
    return 0;
}
