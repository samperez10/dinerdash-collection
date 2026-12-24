"""Emit the SSE2 operand forms in the pinned PFLib build as portable C11."""
from capstone import x86

# Each spelling maps to the lane type, number of lanes written, and operator.
BINARY = {
    "addsd": ("f64", 1, "+"),
    "subsd": ("f64", 1, "-"),
    "mulsd": ("f64", 1, "*"),
    "divsd": ("f64", 1, "/"),
    "addpd": ("f64", 2, "+"),
    "mulpd": ("f64", 2, "*"),
    "andpd": ("u64", 2, "&"),
    "orpd": ("u64", 2, "|"),
    "xorpd": ("u64", 2, "^"),
    "pxor": ("u64", 2, "^"),
    "psubq": ("u64", 2, "-"),
    "psubd": ("u32", 4, "-"),
}


def register(op):
    if op.type != x86.X86_OP_REG or not x86.X86_REG_XMM0 <= op.reg <= x86.X86_REG_XMM7:
        raise ValueError("expected XMM register")
    return f"ctx->xmm[{op.reg - x86.X86_REG_XMM0}]"


def emit(lifter, insn):
    mnemonic = insn.mnemonic
    ops = insn.operands
    dst = ops[0]
    if mnemonic == "stmxcsr":
        return lifter.write_op(dst, "ctx->mxcsr", 4)
    src = ops[1]
    if mnemonic == "movd":
        if dst.type == x86.X86_OP_REG and dst.reg >= x86.X86_REG_XMM0:
            return f"{register(dst)} = (Xmm){{.u32 = {{ {lifter.read_op(src, 4)} }} }};"
        return lifter.write_op(dst, register(src) + ".u32[0]", 4)
    if mnemonic == "pextrw":
        return lifter.write_op(dst, f"{register(src)}.u16[{ops[2].imm & 7}]", 4)
    if mnemonic == "pmovmskb":
        return lifter.write_op(dst, f"xmm_byte_mask({register(src)})", 4)
    if mnemonic == "cvtsd2si":
        return lifter.write_op(dst, f"xmm_to_i32(ctx, {register(src)}.f64[0])", 4)
    if mnemonic in ("movq", "movlpd") and dst.type == x86.X86_OP_MEM:
        return lifter.write_op(dst, register(src) + ".u64[0]", 8)

    target = register(dst)
    if mnemonic == "pinsrw":
        return f"{target}.u16[{ops[2].imm & 7}] = (uint16_t)({lifter.read_op(src, 4)});"
    if mnemonic in ("psllq", "psrlq"):
        shift = "<<" if mnemonic == "psllq" else ">>"
        count = str(src.imm) if src.type == x86.X86_OP_IMM else register(src) + ".u64[0]"
        return (f"{{ uint64_t n = {count}; for (int i = 0; i < 2; ++i) "
                f"{target}.u64[i] = n < 64 ? {target}.u64[i] {shift} n : 0; }}")

    if src.type == x86.X86_OP_MEM:
        if src.size not in (8, 16):
            raise ValueError("unsupported vector memory width")
        source = f"xmm_load(ctx->mem, {lifter.mem_ea(src)}, {src.size})"
    else:
        source = register(src)
    if mnemonic in ("movapd", "movq"):
        return f"{target} = {source};"
    if mnemonic in ("movsd", "movlpd"):
        return f"{target}.u64[0] = {source}.u64[0];"
    if mnemonic == "unpcklpd":
        return f"{target}.u64[1] = {source}.u64[0];"
    if mnemonic == "ucomisd":
        return f"fpu_cmpi(ctx, {target}.f64[0], {source}.f64[0]);"

    # Snapshot before the first write, including for in-place lane shuffles.
    if mnemonic in BINARY:
        lane, count, operator = BINARY[mnemonic]
        body = f"for (int i = 0; i < {count}; ++i) {target}.{lane}[i] {operator}= v.{lane}[i];"
    elif mnemonic in ("cmpltpd", "cmpnlepd"):
        cond = f"{target}.f64[i] < v.f64[i]" if mnemonic == "cmpltpd" else f"!({target}.f64[i] <= v.f64[i])"
        body = f"for (int i = 0; i < 2; ++i) {target}.u64[i] = ({cond}) ? UINT64_MAX : 0;"
    elif mnemonic == "cvtdq2pd":
        body = f"for (int i = 0; i < 2; ++i) {target}.f64[i] = (double)v.i32[i];"
    elif mnemonic == "pshufd":
        body = f"for (int i = 0; i < 4; ++i) {target}.u32[i] = v.u32[({ops[2].imm} >> (2 * i)) & 3];"
    elif mnemonic == "pmaxsw":
        body = f"for (int i = 0; i < 8; ++i) if (v.i16[i] > {target}.i16[i]) {target}.i16[i] = v.i16[i];"
    elif mnemonic == "pcmpeqd":
        body = f"for (int i = 0; i < 4; ++i) {target}.u32[i] = {target}.u32[i] == v.u32[i] ? UINT32_MAX : 0;"
    else:
        raise ValueError(f"unsupported vector instruction {mnemonic}")
    return f"{{ Xmm v = {source}; {body} }}"
