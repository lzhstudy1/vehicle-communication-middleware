#!/usr/bin/env python3
"""DBC -> can_signals.hpp 代码生成器（Intel/Motorola 位提取 + scale + pack）。

用法: python3 dbc_generator.py <input.dbc> <output.hpp>

第 20 周收尾新增（均在代码注释里标了「新增」）：
  1. check_geometry：生成期几何校验，信号占位超出 DLC*8 直接报错，
     不再生成会越界读的代码（实测 60|16@1+ 会让 ASAN 报 stack-buffer-overflow）。
  2. mux 复用信号显式拒绝：生成器没实现按 Mode 选择，静默生成会得到语义错误的代码。
  3. 结构体新增 UNIT / MIN_VALUE / MAX_VALUE 三个常量（从 DBC 的 [min|max] "unit" 解析）。
  4. 结构体新增 pack()：把物理值写回 8 字节帧，检查顺序与 SignalDatabase::pack 完全一致
     （factor=0 / 超出 min~max / NaN / raw 溢出 length 位），方便两条路径逐位对拍。
  5. rawValue 的 IS_INTEL 分支改成 if constexpr，让编译器直接消掉用不到的那一支。
  6. 结构体名查重 + DLC>8 拒绝（本工程帧定长 8 字节，raw 用 uint64 装）。
"""
import re
import sys

# 数值字面量：支持 0.01 / -40 / 1E-005 / .5 这几种写法
_NUM = r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?"

BO_RE = re.compile(
    r"^BO_\s+(?P<id>\d+)\s+(?P<name>[A-Za-z_]\w*)\s*:\s*(?P<dlc>\d+)\s+(?P<sender>\w+)"
)
SG_RE = re.compile(
    r"^SG_\s+(?P<name>[A-Za-z_]\w*)\s*"
    r"(?P<mux>[Mm]\d*M?)?\s*:\s*"
    r"(?P<start>\d+)\|(?P<len>\d+)@(?P<order>[01])(?P<sign>[+-])\s*"
    r"\(\s*(?P<factor>" + _NUM + r")\s*,\s*(?P<offset>" + _NUM + r")\s*\)"
    # 新增：可选的 [min|max] 和 "unit"，DBC 里两者都可能省略
    r"\s*(?:\[\s*(?P<min>" + _NUM + r")\s*\|\s*(?P<max>" + _NUM + r")\s*\])?"
    r'\s*(?:"(?P<unit>[^"]*)")?'
)

CPP_KEYWORDS = {
    "alignas", "alignof", "and", "auto", "bool", "break", "case", "catch", "char",
    "class", "const", "constexpr", "continue", "default", "delete", "do", "double",
    "else", "enum", "explicit", "export", "extern", "false", "float", "for",
    "friend", "goto", "if", "inline", "int", "long", "namespace", "new", "noexcept",
    "not", "nullptr", "operator", "or", "private", "protected", "public", "register",
    "return", "short", "signed", "sizeof", "static", "struct", "switch", "template",
    "this", "throw", "true", "try", "typedef", "typename", "union", "using",
    "virtual", "void", "volatile", "while", "xor",
}


def check_geometry(start, length, intel, dlc, lineno, name):
    """生成期几何校验：信号占位必须全部落在报文长度内。

    Intel   : start 是 LSB 位号，占用 [start, start+length)
    Motorola: start 是 MSB 位号，先换算成大端线性位号
              lin = (start//8)*8 + (7 - start%8)，占用 [lin, lin+length)

    不拦的话生成的 rawValue 会读越界——实测 start=60|len=16@1+ 会让 ASAN 报
    stack-buffer-overflow（读到了 byte 8）。代码生成的价值就是把这种错误
    提前到构建期，而不是留到运行期崩溃。
    """
    if length <= 0:
        raise SystemExit(f"第 {lineno} 行: 信号 {name} 长度非法 ({length})")
    bits = dlc * 8
    lo = start if intel else (start // 8) * 8 + (7 - start % 8)
    if lo < 0 or lo + length > bits:
        order = "@1 (Intel)" if intel else "@0 (Motorola)"
        raise SystemExit(
            f"第 {lineno} 行: 信号 {name} 越界 "
            f"(start={start} len={length} {order} 占用位 {lo}..{lo + length - 1}, "
            f"报文仅有 {bits} 位 / DLC={dlc})"
        )


def parse_dbc(path):
    messages, order, cur = {}, [], None
    struct_names = {}   # 新增：C++ 结构体名 -> 首次出现的行号，用于查重
    with open(path, encoding="utf-8") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("//"):
                continue
            m = BO_RE.match(line)
            if m:
                cur = int(m["id"])
                dlc = int(m["dlc"])
                # 扩展帧 ID 带 bit31 标志
                if cur & 0x80000000:
                    cur &= 0x1FFFFFFF
                # 新增：本工程帧是 uint8_t[8]，raw 用 uint64_t 装，DLC>8 根本放不下
                if dlc > 8:
                    raise SystemExit(
                        f"第 {lineno} 行: DLC={dlc} 超过 8，当前 8 字节定长帧不支持"
                    )
                if cur in messages:
                    raise SystemExit(f"第 {lineno} 行: 重复的报文 ID 0x{cur:X}")
                messages[cur] = {"name": m["name"], "dlc": dlc,
                                 "sender": m["sender"], "signals": []}
                order.append(cur)
                continue
            if line.startswith("SG_"):
                if cur is None:
                    raise SystemExit(f"第 {lineno} 行: SG_ 出现在任何 BO_ 之前")
                s = SG_RE.match(line)
                if not s:
                    raise SystemExit(f"第 {lineno} 行: 信号行解析失败 -> {line}")
                if s["mux"]:
                    # 复用信号（Mode m1 / m2 ...）需要按 Mode 选择，生成器没实现。
                    # 静默当普通信号生成会得到语义错误的代码，且没人会发现。
                    raise SystemExit(
                        f"第 {lineno} 行: 暂不支持复用信号 (mux={s['mux']})，"
                        f"会生成语义错误的代码"
                    )
                name = s["name"]
                if name in CPP_KEYWORDS:
                    name += "_sig"
                start, length = int(s["start"]), int(s["len"])
                intel = s["order"] == "1"
                check_geometry(start, length, intel, messages[cur]["dlc"], lineno, name)

                # 新增：结构体名查重（不同报文拼出同一个 Msg_Sig 会导致重定义）
                full = messages[cur]["name"] + "_" + name
                if full in struct_names:
                    raise SystemExit(
                        f"第 {lineno} 行: 结构体名 {full} 与第 {struct_names[full]} 行重复"
                    )
                struct_names[full] = lineno

                messages[cur]["signals"].append({
                    "name": name,
                    "start": start,
                    "length": length,
                    "intel": intel,
                    "signed": s["sign"] == "-",
                    "factor": float(s["factor"]),
                    "offset": float(s["offset"]),
                    # 新增：DBC 缺省时补 0，避免生成非法字面量
                    "min": float(s["min"]) if s["min"] is not None else 0.0,
                    "max": float(s["max"]) if s["max"] is not None else 0.0,
                    "unit": s["unit"] if s["unit"] is not None else "",
                })
    return messages, order


def cpp_double(x):
    """生成可 round-trip 的 double 字面量。"""
    s = repr(float(x))
    if "." not in s and "e" not in s and "E" not in s:
        s += ".0"
    return s


def cpp_cstr(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def generate_cpp(messages, order, src_name):
    out = []
    w = out.append
    w("// @generated by scripts/dbc_generator.py from %s -- 请勿手改" % src_name)
    w("#pragma once")
    w("#include <cstdint>")
    w("#include <cmath>    // 新增: pack() 里用 std::isfinite / std::llround")
    w("")
    w("namespace can_signals {")
    for msg_id in order:
        msg = messages[msg_id]
        w("")
        w("// ---- BO_ %d %s : %d %s ----" % (msg_id, msg["name"], msg["dlc"], msg["sender"]))
        for sig in msg["signals"]:
            length = sig["length"]
            w("")
            w("struct %s_%s {" % (msg["name"], sig["name"]))
            w("    static constexpr uint32_t MSG_ID    = 0x%X;" % msg_id)
            w("    static constexpr const char* NAME   = %s;" % cpp_cstr(sig["name"]))
            # 新增：单位 / 量程，漂移测试会拿它跟 SignalDatabase 的 min_num/max_num/unit 比
            w("    static constexpr const char* UNIT   = %s;" % cpp_cstr(sig["unit"]))
            w("    static constexpr double   MIN_VALUE = %s;" % cpp_double(sig["min"]))
            w("    static constexpr double   MAX_VALUE = %s;" % cpp_double(sig["max"]))
            w("    static constexpr uint8_t  START_BIT = %d;" % sig["start"])
            w("    static constexpr uint8_t  LENGTH    = %d;" % length)
            w("    static constexpr bool     IS_INTEL  = %s;" % ("true" if sig["intel"] else "false"))
            w("    static constexpr bool     IS_SIGNED = %s;" % ("true" if sig["signed"] else "false"))
            w("    static constexpr double   FACTOR    = %s;" % cpp_double(sig["factor"]))
            w("    static constexpr double   OFFSET    = %s;" % cpp_double(sig["offset"]))
            w("")
            w("    static uint64_t rawValue(const uint8_t* d) {")
            w("        uint64_t v = 0;")
            w("        int byte = START_BIT / 8;")
            w("        int bit  = START_BIT % 8;")
            w("        for (uint8_t i = 0; i < LENGTH; ++i) {")
            w("            const bool one = ((d[byte] >> bit) & 1u) != 0;")
            # 新增：if constexpr，另一边在编译期就被丢掉，不再参与代码生成
            w("            if constexpr (IS_INTEL) {             // start = LSB 位号")
            w("                if (one) v |= (uint64_t{1} << i);")
            w("                if (++bit == 8) { bit = 0; ++byte; }")
            w("            } else {                              // start = MSB 位号")
            w("                if (one) v |= (uint64_t{1} << (LENGTH - 1 - i));")
            w("                if (bit == 0) { bit = 7; ++byte; } else { --bit; }")
            w("            }")
            w("        }")
            w("        return v;")
            w("    }")
            w("")
            w("    static double unpack(const uint8_t* d) {")
            w("        const uint64_t raw = rawValue(d);")
            w("        int64_t v;")
            w("        if constexpr (IS_SIGNED) {")
            w("            if (LENGTH >= 64) {")
            w("                v = static_cast<int64_t>(raw);")
            w("            } else {")
            w("                const uint64_t m = uint64_t{1} << (LENGTH - 1);")
            w("                v = static_cast<int64_t>((raw ^ m) - m);")
            w("            }")
            w("        } else {")
            w("            v = static_cast<int64_t>(raw);")
            w("        }")
            w("        return static_cast<double>(v) * FACTOR + OFFSET;")
            w("    }")
            w("")
            # ---------------- 新增：writeBits（unpack 的逆操作） ----------------
            w("    static void writeBits(uint64_t raw, uint8_t* d) {")
            w("        int byte = START_BIT / 8;")
            w("        int bit  = START_BIT % 8;")
            w("        for (uint8_t i = 0; i < LENGTH; ++i) {")
            w("            // Intel 第 i 个物理位就是 raw 的第 i 位；Motorola 正相反")
            w("            const uint8_t idx = IS_INTEL ? i : static_cast<uint8_t>(LENGTH - 1 - i);")
            w("            const uint8_t m   = static_cast<uint8_t>(1u << bit);")
            w("            if ((raw >> idx) & 1u) d[byte] |= m;")
            w("            else                   d[byte] &= static_cast<uint8_t>(~m);")
            w("            if constexpr (IS_INTEL) {")
            w("                if (++bit == 8) { bit = 0; ++byte; }")
            w("            } else {")
            w("                if (bit == 0) { bit = 7; ++byte; } else { --bit; }")
            w("            }")
            w("        }")
            w("    }")
            w("")
            # ---------------- 新增：pack ----------------
            w("    // 物理值 -> 帧。失败返回 false 且不修改 d。")
            w("    // 检查顺序与 SignalDatabase::pack 完全一致，便于两条路径逐位对拍。")
            w("    static bool pack(double value, uint8_t* d) {")
            w("        if (!(FACTOR != 0.0)) return false;                            // factor=0 无法反算")
            w("        if (!(value >= MIN_VALUE && value <= MAX_VALUE)) return false; // NaN 也会被挡")
            w("        const double raw_d = (value - OFFSET) / FACTOR;")
            w("        if (!std::isfinite(raw_d)) return false;")
            w("        const int64_t v = static_cast<int64_t>(std::llround(raw_d));")
            w("        if constexpr (IS_SIGNED) {")
            if length < 64:
                lo = -(1 << (length - 1))
                hi = (1 << (length - 1)) - 1
                w("            if (v < %dLL || v > %dLL) return false;" % (lo, hi))
            else:
                w("            // LENGTH==64: int64_t 本身就能装下任何有符号值，无需再查")
            w("        } else {")
            w("            if (v < 0) return false;")
            if length < 64:
                # 用生成期算好的字面量，避免在 C++ 里写 1ULL<<64 这种 UB
                w("            if (static_cast<uint64_t>(v) > 0x%XULL) return false;"
                  % ((1 << length) - 1))
            else:
                w("            // LENGTH==64: uint64_t 全范围，v>=0 已够")
            w("        }")
            w("        writeBits(static_cast<uint64_t>(v), d);")
            w("        return true;")
            w("    }")
            w("};")
    w("")
    w("}  // namespace can_signals")
    w("")
    return "\n".join(out)


def main(argv):
    if len(argv) != 3:
        raise SystemExit("用法: python3 dbc_generator.py <input.dbc> <output.hpp>")
    src, dst = argv[1], argv[2]
    messages, order = parse_dbc(src)
    with open(dst, "w", encoding="utf-8") as f:
        f.write(generate_cpp(messages, order, src))
    n_sig = sum(len(m["signals"]) for m in messages.values())
    print("生成 %s: %d 条报文, %d 个信号" % (dst, len(messages), n_sig))


if __name__ == "__main__":
    main(sys.argv)
