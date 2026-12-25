#!/bin/bash
# Copyright (C) 2026 Lubos Dolezel
# usage: check.sh <int16-interface module> <outdir>
set -eu
module=$1
out=$2
mkdir -p "$out"
"$module" "$out/vertex.spv" "$out/fragment.spv"
fail=0
for stage in vertex fragment; do
	spirv-val --target-env vulkan1.3 "$out/$stage.spv"
	spirv-dis "$out/$stage.spv" > "$out/$stage.spvasm"
	# every Input and Output variable of a 16-bit integer type would be named after a short type
	if grep -E "OpTypePointer (Input|Output) %(v[0-9])?u?short" "$out/$stage.spvasm"; then
		echo "FAIL: $stage has a 16-bit integer interface variable"
		fail=1
	fi
done
# the ushort attribute is narrowed after the load, the short varying sign-extended where it is stored
if ! grep -q "OpTypePointer Input %v2uint" "$out/vertex.spvasm" || ! grep -q " OpUConvert " "$out/vertex.spvasm" \
	|| ! grep -q " OpSConvert " "$out/vertex.spvasm"; then
	echo "FAIL: the vertex function does not widen its 16-bit attribute and varying"
	fail=1
fi
# the varying is read as a 32-bit signed input, the ushort4 color is zero-extended into an unsigned output
if ! grep -q "OpTypePointer Input %v2int" "$out/fragment.spvasm" || ! grep -q "OpTypePointer Output %v4uint" "$out/fragment.spvasm" \
	|| ! grep -q " OpUConvert %v4uint" "$out/fragment.spvasm"; then
	echo "FAIL: the fragment function does not widen its 16-bit input and color"
	fail=1
fi
if ! grep -q "OpDecorate %[0-9a-z_]* Flat" "$out/fragment.spvasm"; then
	echo "FAIL: the integer input is not decorated Flat"
	fail=1
fi
[ "$fail" = 0 ] && echo PASS
exit $fail
