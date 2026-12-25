"""Compare each lifted PFLib SIMD site to one original instruction in Unicorn."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from unicorn import Uc, UC_ARCH_X86, UC_MODE_32
from unicorn import x86_const as x86

ROOT = Path(__file__).resolve().parents[1]
BASE = 0x10000000
SCRATCH = 0x20000
GPRS = [x86.UC_X86_REG_EAX, x86.UC_X86_REG_ECX, x86.UC_X86_REG_EDX,
        x86.UC_X86_REG_EBX, x86.UC_X86_REG_ESP, x86.UC_X86_REG_EBP,
        x86.UC_X86_REG_ESI, x86.UC_X86_REG_EDI]
STATE = struct.Struct("<9I128s256s")
DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include "recomp_runtime.h"

int main(void) {
    CpuContext cpu = {.mxcsr = 0x1f80};
    CpuContext* ctx = &cpu;
    cpu.mem = calloc(/* MEM_SIZE */, 1);
    if (!cpu.mem) return 1;
    FILE* image = fopen("image.bin", "rb");
    if (!image) return 2;
    size_t size = fread(cpu.mem + /* IMAGE_BASE */, 1, /* IMAGE_SIZE */, image);
    if (!size || ferror(image)) return 3;
    fclose(image);
    uint32_t address;
    while (fread(&address, 4, 1, stdin)) {
        cpu.mxcsr = 0x1f80;
        if (!fread(&cpu.eax, 36, 1, stdin) || !fread(cpu.xmm, 128, 1, stdin)
                || !fread(cpu.mem + 0x20000, 256, 1, stdin)) return 4;
        switch (address) {
            /* CASES */
            default: return 5;
        }
        fwrite(&cpu.eax, 36, 1, stdout);
        fwrite(cpu.xmm, 128, 1, stdout);
        fwrite(cpu.mem + 0x20000, 256, 1, stdout);
    }
    free(cpu.mem);
    return 0;
}
"""


def sites(directory):
    counts = json.loads((directory / "recomp_manifest.json").read_text())["simd_emitted"]
    cases = {}
    pattern = re.compile(r"    (.+?) /\* 0x([0-9a-f]+): (\w+) (.*) \*/$")
    for chunk in sorted(directory.glob("recomp_??.c")):
        for line in chunk.read_text().splitlines():
            match = pattern.match(line)
            if match and match[3] in counts:
                if match[3] == "movsd" and "xmm" not in match[4]:
                    continue
                address = int(match[2], 16)
                cases[address] = (match[1], match[3] + " " + match[4])
    if len(cases) != sum(counts.values()) or not cases:
        raise ValueError(f"SIMD census mismatch: {len(cases)} vs {sum(counts.values())}")
    return cases


def run_reference(vm, address, state, end_va):
    values = STATE.unpack(state)
    for reg, value in zip(GPRS, values[:8]):
        vm.reg_write(reg, value)
    vm.reg_write(x86.UC_X86_REG_EFLAGS, values[8])
    vm.reg_write(x86.UC_X86_REG_MXCSR, 0x1f80)
    for index in range(8):
        bits = values[9][16 * index:16 * (index + 1)]
        vm.reg_write(x86.UC_X86_REG_XMM0 + index, int.from_bytes(bits, "little"))
    vm.mem_write(SCRATCH, values[10])
    vm.emu_start(address, end_va, count=1)
    regs = [vm.reg_read(reg) for reg in GPRS]
    vector = b"".join(vm.reg_read(x86.UC_X86_REG_XMM0 + i).to_bytes(16, "little") for i in range(8))
    return STATE.pack(*regs, vm.reg_read(x86.UC_X86_REG_EFLAGS), vector, bytes(vm.mem_read(SCRATCH, 256)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("generated", type=Path)
    args = parser.parse_args()
    root_dir = args.generated.resolve()
    directory = root_dir / "dll" if (root_dir / "dll" / "recomp_manifest.json").is_file() else root_dir / "exe"
    manifest = json.loads((directory / "recomp_manifest.json").read_text())
    image_base = int(manifest["image_base"])
    image_size = int(manifest["image_size"])
    map_size = (image_size + 0xFFFF) & ~0xFFFF
    mem_size = image_base + map_size
    cases = sites(directory)
    vm = Uc(UC_ARCH_X86, UC_MODE_32)
    vm.reg_write(x86.UC_X86_REG_CR4, 0x600)
    vm.mem_map(image_base, map_size)
    vm.mem_write(image_base, (directory / "image.bin").read_bytes())
    vm.mem_map(0x10000, 0x30000)
    inputs = bytearray()
    expected = []
    reg_names = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi")
    scratch_init = struct.pack("<32d", *(float(i + 1) for i in range(32)))
    for address, (_, asm) in cases.items():
        base_regs = [0, 45, 127, 8, SCRATCH, 4, 0, SCRATCH + 32]
        for idx, rname in enumerate(reg_names):
            if f"[{rname}" in asm and f"{rname}*" not in asm:
                base_regs[idx] = SCRATCH + 64 if rname == "ebp" else SCRATCH
        for seed in (0, 1, 64):
            vectors = b"".join(struct.pack("<dd", (i + 1.5) * (-1)**i, i + 2.25) for i in range(8))
            if seed:
                vectors = b"".join(struct.pack("<QQ", seed + i, 0x8000000000000010 + i) for i in range(8))
            state = STATE.pack(*base_regs, 0x8d7, vectors, scratch_init)
            inputs.extend(struct.pack("<I", address) + state)
            expected.append((address, seed, run_reference(vm, address, state, image_base + map_size)))
    with tempfile.TemporaryDirectory() as tmp:
        code = Path(tmp) / "driver.c"
        binary = Path(tmp) / "driver"
        statements = [f"case 0x{address:x}: {{ {body} }} break;" for address, (body, _) in cases.items()]
        src = (
            DRIVER.replace("/* MEM_SIZE */", f"0x{mem_size:x}u")
            .replace("/* IMAGE_BASE */", f"0x{image_base:x}u")
            .replace("/* IMAGE_SIZE */", f"0x{image_size:x}u")
            .replace("/* CASES */", "\n".join(statements))
        )
        code.write_text(src)
        subprocess.run(["cc", "-std=c11", "-O1", "-I", ROOT / "runtime", code, "-lm", "-o", binary], check=True)
        output = subprocess.check_output([binary], cwd=directory, input=bytes(inputs))
    errors = []
    for index, (address, seed, reference) in enumerate(expected):
        actual = output[index * STATE.size:(index + 1) * STATE.size]
        if actual != reference:
            errors.append((hex(address), cases[address][1], seed))
    if errors:
        raise SystemExit(f"{len(errors)} mismatches: {errors[:8]}")
    print(f"{len(cases)} SIMD sites passed {len(expected)} comparisons")


if __name__ == "__main__":
    main()
