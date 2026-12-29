# Copyright (C) 2026 Lubos Dolezel

"""Validate and run both compilers on initialized variants of the type-only fixtures."""

import json
from pathlib import Path
import re
import subprocess
import sys

out, mslc, assembler, translator, validator, runner = sys.argv[1:]
out = Path(out)
root = Path(__file__).resolve().parent
wrap = root.parent / "air-ops" / "make-metallib.py"
failures = []
readbacks = []


def command(*args, expected_error=None):
    result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if expected_error is not None:
        if result.returncode == 0 or expected_error not in result.stdout:
            raise RuntimeError(f"Expected {expected_error}: {result.stdout}")
    elif result.returncode == 77 and args[0] == runner:
        print("SKIP read-back without a Vulkan device")
    elif result.returncode:
        invocation = "lavapipe read-back" if args[0] == runner else ' '.join(map(str, args))
        raise RuntimeError(f"{invocation}\n{result.stdout}")
    print(result.stdout, end="")


def source(form, text, expected_error=None):
    msl = out / f"{form}.metal"
    spv = out / f"{form}-source.spv"
    reflection = spv.with_suffix(".json")
    msl.write_text(text)
    command(mslc, "-V", "--reflect", reflection, "-o", spv, msl, expected_error=expected_error)
    if expected_error is not None:
        return
    command(validator, "--target-env", "vulkan1.3", spv)
    function, = json.loads(reflection.read_text())["entry_points"]
    imageblock = function["imageblock"]
    args = [str(imageblock[key]) for key in
            ("width_spec_id", "height_spec_id", "word_count_spec_id", "sample_length", "storage_element_size")]
    for binding in function["bindings"]:
        args.extend([binding["kind"], str(binding["metal_index"]),
                     str(binding["descriptor"]["binding"]), binding.get("texture_access", "-")])
    readbacks.extend([form, str(spv), *args, "--"])


def air(form, text, expected_error=None):
    ll = out / f"{form}.ll"
    module = ll.with_suffix(".air")
    library = ll.with_suffix(".metallib")
    spv = ll.with_suffix(".spv")
    ll.write_text(text)
    command(assembler, ll, "-o", module)
    command(sys.executable, wrap, module, library, "kernel:f")
    if expected_error is not None:
        readbacks.extend([f"refused:{expected_error}", str(library), "--"])
        return
    command(translator, library, spv)
    command(validator, "--target-env", "vulkan1.3", spv)
    readbacks.extend([form, str(library), "--"])


integer_bases = {"int": -100, "uint": 0x80000000, "short": -30000, "ushort": 60000}
# Encode scalar/vector texture results from every MSL 2.7 pixel storage layout.
pixel_formats = {
    "r8unorm": ("unorm1x8", 8, "half"),
    "r8snorm": ("snorm1x8", 8, "half"),
    "r16unorm": ("unorm1x16", 16, "float"),
    "r16snorm": ("snorm1x16", 16, "float"),
    "rg8unorm": ("unorm2x8", 16, "half2"),
    "rg8snorm": ("snorm2x8", 16, "half2"),
    "rg16unorm": ("unorm2x16", 32, "float2"),
    "rg16snorm": ("snorm2x16", 32, "float2"),
    "rgba8unorm": ("unorm4x8", 32, "half4"),
    "rgba8snorm": ("snorm4x8", 32, "half4"),
    "rgba16unorm": ("unorm4x16", 64, "float4"),
    "rgba16snorm": ("snorm4x16", 64, "float4"),
    "srgba8unorm": ("unorm4x8.srgb", 32, "half4"),
    "rgb10a2": ("unorm.rgb10a2", 32, "half4"),
    "rg11b10f": ("unorm.rg11b10f", 32, "half3"),
    "rgb9e5": ("unorm.rgb9e5", 32, "half3"),
}


def initialize(metal, air_ir, member_offset):
    member = re.search(r"struct C \{ (\S+) m;", metal)[1]
    pixel = "<" in member
    pixel_name, _, alu = member.rstrip(">").partition("<") if pixel else ("", "", member)
    lanes = int(alu[-1]) if alu[-1].isdigit() else 1
    scalar = alu.rstrip("0123456789")
    initialize_base = integer_bases.get(scalar, 0)
    if initialize_base:
        values = [f"{scalar}({initialize_base} + int(seed) + {lane})"
                  if initialize_base < 0 else f"{scalar}({initialize_base}u + seed + {lane}u)"
                  for lane in range(lanes)]
    else:
        if pixel_name == "srgba8unorm":
            values = [f"{scalar}(seed & 1u)"] * lanes
        else:
            factor = "-0.125" if "snorm" in pixel_name else "0.125"
            values = [f"{scalar}(seed) * {scalar}({factor})" if pixel else f"{scalar}(seed + {lane}u)"
                      for lane in range(lanes)]
    metal = metal.replace("    if (all(l == 0))", "    uint seed = 1u + uint(l.x) + 2u * uint(l.y);\n"
                          f"    threadgroup_imageblock C* cell = b.data(l);\n"
                          f"    cell->m = {alu}({', '.join(values)});\n"
                          "    threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);\n"
                          "    if (all(l == 0))")
    if member_offset:
        metal = metal.replace(f"{member} m; float other;", f"float other; {member} m;")

    component = {"half": "half", "float": "float", "int": "i32", "uint": "i32",
                 "short": "i16", "ushort": "i16"}[scalar]
    value_type = component if lanes == 1 else f"<{lanes} x {component}>"
    instructions = [
        "  %cell = call ptr addrspace(4) @air.imageblock_data(<2 x i16> %2, i32 0, i16 0)",
        "  %x = extractelement <2 x i16> %2, i32 0",
        "  %y = extractelement <2 x i16> %2, i32 1",
        "  %row = mul i16 %y, 2",
        "  %cellIndex = add i16 %x, %row",
    ]
    if member_offset:
        instructions.append(f"  %member = getelementptr i8, ptr addrspace(4) %cell, i64 {member_offset}")
    if component == "i32":
        instructions.append("  %wide = zext i16 %cellIndex to i32")
    current = "poison"
    for channel in range(lanes):
        operand = f"%value{channel}"
        if initialize_base:
            seed = "%wide" if component == "i32" else "%cellIndex"
            instructions.append(f"  {operand} = add {component} {seed}, {initialize_base + channel + 1}")
        else:
            instructions.append(f"  %seed{channel} = add i16 %cellIndex, {1 if pixel else channel + 1}")
            seed = f"%seed{channel}"
            if pixel_name == "srgba8unorm":
                instructions.append(f"  %parity{channel} = and i16 {seed}, 1")
                seed = f"%parity{channel}"
            instructions.append(f"  {operand} = uitofp i16 {seed} to {component}")
            if pixel and pixel_name != "srgba8unorm":
                negative = "snorm" in pixel_name
                factor = ("0xHB000" if negative else "0xH3000") if component == "half" else (
                    "-1.250000e-01" if negative else "1.250000e-01")
                instructions.append(f"  %scaled{channel} = fmul {component} {operand}, {factor}")
                operand = f"%scaled{channel}"
        if lanes == 1:
            current = operand
        else:
            instructions.append(f"  %vector{channel} = insertelement {value_type} {current}, {component} {operand}, i32 {channel}")
            current = f"%vector{channel}"

    if pixel:
        pack, bits, _ = pixel_formats[pixel_name]
        token = f"{'v' + str(lanes) if lanes > 1 else ''}f{16 if component == 'half' else 32}"
        packed = f"i{bits}"
        name = f"air.pack.{pack}.{token}"
        instructions.append(f"  %packed = call {packed} @{name}({value_type} {current})")
        air_ir += f"\ndeclare {packed} @{name}({value_type})\n"
        value_type, current = packed, "%packed"

    # The source barrier is the AIR workgroup barrier used in ibshared.ll.
    instructions.extend([
        f"  store {value_type} {current}, ptr addrspace(4) {'%member' if member_offset else '%cell'}, align 1",
        "  call void @air.wg.barrier(i32 8, i32 1)",
    ])
    air_ir += "\ndeclare void @air.wg.barrier(i32, i32)\n"
    air_ir = air_ir.replace("  %4 = icmp", "\n".join(instructions) + "\n  %4 = icmp", 1)
    if member_offset:
        air_ir = air_ir.replace("  tail call void @air.write_imageblock", f"  %plane = getelementptr i8, ptr addrspace(4) %7, i64 {member_offset}\n"
                               "  tail call void @air.write_imageblock", 1)
        air_ir = air_ir.replace("i8 addrspace(4)* nocapture %7,", "ptr addrspace(4) nocapture %plane,", 1)
    return metal, air_ir


def run(label, action, *args):
    try:
        action(*args)
    except (RuntimeError, ValueError, KeyError, OSError) as error:
        print(f"FAIL {label}: {error}", flush=True)
        failures.append(label)


for fixture in sorted((root / "forms").glob("*.metal")):
    form = fixture.stem
    metal = fixture.read_text()
    if form == "s_origin":
        run(form, source, form, metal, "takes slice(member) or slice(member, size)")
    elif form == "s_half3":
        run(form, source, form, metal, "scalar, 2-vector or 4-vector")
    else:
        ll = fixture.with_suffix(".ll")
        metal, air_ir = initialize(metal, ll.read_text(), 8 if form == "s_float2" else 0)
        run(form + " mslc", source, form, metal)
        run(form + " AIR", air, form, air_ir)

# Complete the integer vector widths using the matching scalar AIR forms.
for scalar, fixture, widths in (("int", "s_int", (2, 4)), ("uint", "s_int", (1, 2)),
                                ("short", "s_ushort", (1, 4)), ("ushort", "s_ushort", (2, 4))):
    template = root / "forms" / fixture
    original = "int" if fixture == "s_int" else "ushort"
    bits = 32 if fixture == "s_int" else 16
    for width in widths:
        suffix = str(width) if width > 1 else ""
        form = "integer-" + scalar + suffix
        metal = template.with_suffix(".metal").read_text()
        metal = metal.replace(f"{original} m;", f"{scalar}{suffix} m;").replace(f"texture2d<{original},", f"texture2d<{scalar},")
        air_ir = template.with_suffix(".ll").read_text()
        air_ir = air_ir.replace(f"texture2d<{original},", f"texture2d<{scalar},")
        if suffix:
            air_ir = air_ir.replace(f"_2d.i{bits}", f"_2d.v{width}i{bits}")
        layout_size = (bits // 8) * width
        other_offset = (layout_size + 3) & ~3
        alignment = max(layout_size, 4)
        block_size = (other_offset + 4 + alignment - 1) & ~(alignment - 1)
        air_ir = air_ir.replace('"air.imageblock_data_size", i32 8', f'"air.imageblock_data_size", i32 {block_size}')
        air_ir = air_ir.replace(f'!14 = !{{i32 0, i32 {bits // 8}, i32 0, !"{original}", !"m", i32 4,',
                                f'!14 = !{{i32 0, i32 {layout_size}, i32 0, !"{scalar}{suffix}", !"m", i32 {other_offset},')
        metal, air_ir = initialize(metal, air_ir, 0)
        run(form + " mslc", source, form, metal)
        run(form + " AIR", air, form, air_ir)

# The compiler fixtures spell three formats. Exercise the remaining table entries
# with the same AIR ABI and with matching MSL members.
for name, (_, bits, alu) in pixel_formats.items():
    if name in ("r8unorm", "rgba8unorm", "rgb10a2"):
        continue
    form = f"pixel-{name}"
    template = root / "forms" / "s_r8unorm_half"
    member_bytes = bits // 8
    other_offset = (member_bytes + 3) & ~3
    metal = template.with_suffix(".metal").read_text().replace("r8unorm<half>", f"{name}<{alu}>")
    air_ir = template.with_suffix(".ll").read_text().replace("_2d.r8unorm", f"_2d.{name}")
    air_ir = air_ir.replace("r8unorm<half>", f"{name}<{alu}>")
    if alu.startswith("float"):
        metal = metal.replace("texture2d<half", "texture2d<float")
        air_ir = air_ir.replace("texture2d<half", "texture2d<float")
    air_ir = air_ir.replace('"air.imageblock_data_size", i32 8', f'"air.imageblock_data_size", i32 {other_offset + 4}')
    air_ir = air_ir.replace('!14 = !{i32 0, i32 1,', f'!14 = !{{i32 0, i32 {member_bytes},')
    air_ir = air_ir.replace('!"m", i32 4,', f'!"m", i32 {other_offset},')
    metal, air_ir = initialize(metal, air_ir, 0)
    run(form + " mslc", source, form, metal)
    run(form + " AIR", air, form, air_ir)

for form in ("ibshared", "ibtypes"):
    run(form, source, form, (root / f"{form}.metal").read_text())

base = (root / "forms" / "s_half4.ll").read_text()
# Both members have the same valid slice type. Keep the condition live at the call.
choice_base = base.replace('i32 8, i32 4, i32 0, !"float", !"other"',
                           'i32 8, i32 8, i32 0, !"half4", !"other"')
choice_base = choice_base.replace("br i1 %5, label %6, label %8", "br label %6")

call = "  tail call void @air.write_imageblock"
pointer = "i8 addrspace(4)* nocapture %7,"
selected = "  %slicePointer = select i1 %5, ptr addrspace(4) %7, ptr addrspace(4) %otherMember\n"
other = "  %otherMember = getelementptr i8, ptr addrspace(4) %7, i64 8\n"
select_case = choice_base.replace(call, other + selected + call).replace(pointer, "ptr addrspace(4) nocapture %slicePointer,")
run("select", air, "slice-select", select_case, "slice pointer through phi or select")

phi = ("  br i1 %5, label %first, label %second\n"
       "first:\n  br label %merged\n"
       "second:\n  br label %merged\n"
       "merged:\n"
       "  %slicePointer = phi ptr addrspace(4) [ %7, %first ], [ %otherMember, %second ]\n")
phi_case = choice_base.replace(call, other + phi + call).replace(pointer, "ptr addrspace(4) nocapture %slicePointer,")
run("phi", air, "slice-phi", phi_case, "slice pointer through phi or select")

dynamic = ("  %index = extractelement <2 x i16> %2, i32 0\n"
           "  %slicePointer = getelementptr i8, ptr addrspace(4) %7, i16 %index\n")
offset_case = base.replace(call, dynamic + call).replace(pointer, "ptr addrspace(4) nocapture %slicePointer,")
run("dynamic", air, "slice-dynamic", offset_case, "slice member offset is not constant")

multisample = "multisampled explicit imageblock slice destinations"
run("multisample AIR", air, "slice-multisample", base.replace(
    "air.write_imageblock_slice_to_texture_2d.", "air.write_imageblock_slice_to_texture_2d_ms."), multisample)
msl = (root / "forms" / "s_half4.metal").read_text()
run("multisample mslc", source, "slice-multisample", msl.replace("texture2d<half, access::write>",
    "texture2d_ms<half, access::read>"), "multisampled imageblock slice destinations")

run("read-back", command, runner, "--batch", *readbacks)
sys.exit(bool(failures))
