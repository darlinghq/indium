# Copyright (C) 2026 Lubos Dolezel

"""Generate synthetic AIR for the packed conversions in MSL chapter 8."""

import argparse
from pathlib import Path
import subprocess
import sys

FORMATS = [
    ("unorm1x8", 1, 8), ("snorm1x8", 1, 8),
    ("unorm1x16", 1, 16), ("snorm1x16", 1, 16),
    ("unorm2x8", 2, 16), ("snorm2x8", 2, 16),
    ("unorm2x16", 2, 32), ("snorm2x16", 2, 32),
    ("unorm4x8", 4, 32), ("snorm4x8", 4, 32),
    ("unorm4x16", 4, 64), ("snorm4x16", 4, 64),
    ("unorm4x8.srgb", 4, 32), ("unorm.rgb10a2", 4, 32),
    ("unorm.rg11b10f", 3, 32), ("unorm.rgb9e5", 3, 32),
]

TEMPLATE = Path(__file__).with_name("shadersrc").joinpath("air-unpack.ll").read_text()
HEADER = TEMPLATE[TEMPLATE.index("target datalayout"):TEMPLATE.index("; out[id")]
METADATA = """!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 2, i32 0}
!1 = !{!"Metal", i32 2, i32 2, i32 0}
!2 = !{ptr @convert, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"in"}
!7 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
"""


def types(lanes, bits, precision):
    scalar = "half" if precision == 16 else "float"
    samples = scalar if lanes == 1 else f"<{lanes} x {scalar}>"
    suffix = f"f{precision}" if lanes == 1 else f"v{lanes}f{precision}"
    return samples, f"i{bits}", suffix


def separate(name, lanes, bits, precision, direction):
    samples, word, suffix = types(lanes, bits, precision)
    input_type, output_type = (samples, word) if direction == "pack" else (word, samples)
    function = f"air.{direction}.{name}.{suffix}"
    return [
        f"%value = load {input_type}, ptr addrspace(1) %in, align 4",
        f"%result = call {output_type} @{function}({input_type} %value)",
        f"store {output_type} %result, ptr addrspace(1) %out, align 4",
    ], [f"declare {output_type} @{function}({input_type})"]


def readback():
    # One row takes a 64-bit packed input and four pack channels in each precision. Each conversion
    # writes two packed words followed by the unpacked channels as float bits.
    body = ["%row = zext i32 %id to i64", "%ib = mul i64 %row, 10",
            f"%ob = mul i64 %row, {len(FORMATS) * 2 * 6}"]
    declarations = []
    for i, t in enumerate(("i64", "float", "float", "float", "float", "i32", "i32", "i32", "i32")):
        slot = 0 if i == 0 else i + 1
        body.extend([f"%in{i} = add i64 %ib, {slot}",
                     f"%ip{i} = getelementptr i32, ptr addrspace(1) %in, i64 %in{i}",
                     f"%v{i} = load {t}, ptr addrspace(1) %ip{i}, align 4"])

    for index, (name, lanes, bits) in enumerate(FORMATS):
        for j, precision in enumerate((32, 16)):
            samples, word, suffix = types(lanes, bits, precision)
            tag = f"c{index}_{j}"
            prefix = f"%{tag}"
            pack = f"air.pack.{name}.{suffix}"
            unpack = f"air.unpack.{name}.{suffix}"
            declarations.extend([f"declare {word} @{pack}({samples})", f"declare {samples} @{unpack}({word})"])
            scalar = "half" if precision == 16 else "float"
            vector = "poison"
            for lane in range(lanes):
                sample = f"%v{lane + 1}"
                if precision == 16:
                    narrowed = f"{prefix}h{lane}"
                    body.extend([f"{narrowed}bits = trunc i32 %v{lane + 5} to i16",
                                 f"{narrowed} = bitcast i16 {narrowed}bits to half"])
                    sample = narrowed
                if lanes > 1:
                    assembled = f"{prefix}v{lane}"
                    body.append(f"{assembled} = insertelement {samples} {vector}, {scalar} {sample}, i32 {lane}")
                    vector = assembled
                else:
                    vector = sample

            packed = "%v0"
            if bits != 64:
                packed = f"{prefix}word"
                body.append(f"{packed} = trunc i64 %v0 to {word}")
            body.extend([f"{prefix}p = call {word} @{pack}({samples} {vector})",
                         f"{prefix}u = call {samples} @{unpack}({word} {packed})"])
            data = [(word, f"{prefix}p")]
            for lane in range(lanes):
                sample = f"{prefix}u"
                if lanes > 1:
                    sample = f"{prefix}lane{lane}"
                    body.append(f"{sample} = extractelement {samples} {prefix}u, i32 {lane}")
                if precision == 16:
                    widened = f"{prefix}f{lane}"
                    body.append(f"{widened} = fpext half {sample} to float")
                    sample = widened
                data.append(("float", sample))
            for lane, (t, value) in enumerate(data):
                if lane == 0 and bits < 32:
                    body.append(f"{prefix}z = zext {word} {value} to i32")
                    t, value = "i32", f"{prefix}z"
                slot = (index * 2 + j) * 6 + (lane + 1 if lane else 0)
                body.extend([f"{prefix}o{lane} = add i64 %ob, {slot}",
                             f"{prefix}op{lane} = getelementptr i32, ptr addrspace(1) %out, i64 {prefix}o{lane}",
                             f"store {t} {value}, ptr addrspace(1) {prefix}op{lane}, align 4"])
    return body, declarations


def assemble(directory, basename, content, llvm_as):
    body, declarations = content
    ll = directory / f"{basename}.ll"
    air = ll.with_suffix(".air")
    ll.write_text(
        '; Copyright (C) 2026 Lubos Dolezel\n'
        f'{HEADER}define void @convert(ptr addrspace(1) %out, ptr addrspace(1) %in, i32 %id) {{\n'
        + "".join(f"  {line}\n" for line in body) + "  ret void\n}\n\n"
        + "\n".join(declarations) + "\n\n" + METADATA
    )
    subprocess.run([llvm_as, ll, "-o", air], check=True)
    wrapper = Path(__file__).resolve().parent.parent / "air-ops" / "make-metallib.py"
    subprocess.run([sys.executable, wrapper, air, ll.with_suffix(".metallib"), "kernel:convert"], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("llvm_as")
    parser.add_argument("--separate", action="store_true", help="generate one module per instruction-count case")
    args = parser.parse_args()
    args.directory.mkdir(parents=True, exist_ok=True)
    if args.separate:
        for name, lanes, bits in FORMATS:
            for precision in (32, 16):
                for direction in ("pack", "unpack"):
                    assemble(args.directory, f"{name}-{direction}-{precision}",
                             separate(name, lanes, bits, precision, direction), args.llvm_as)
    else:
        assemble(args.directory, "air-packing", readback(), args.llvm_as)


if __name__ == "__main__":
    main()
