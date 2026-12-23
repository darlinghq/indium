#!/bin/bash
# Copyright (C) 2026 Lubos Dolezel
# usage: check.sh <half-interface module> <outdir>
set -eu
module=$1
out=$2
mkdir -p "$out"
"$module" "$out/vertex.spv" "$out/fragment.spv"
fail=0
for stage in vertex fragment; do
	spirv-val --target-env vulkan1.3 "$out/$stage.spv"
	spirv-dis "$out/$stage.spv" > "$out/$stage.spvasm"
	# every Input and Output variable of a 16-bit float type would be named after a half type
	if grep -E "OpTypePointer (Input|Output) %(v[0-9])?half" "$out/$stage.spvasm"; then
		echo "FAIL: $stage has a 16-bit float interface variable"
		fail=1
	fi
done
# the vertex function narrows the varying it stores; the fragment function converts both inputs and the color
vertex=$(grep -c " OpFConvert " "$out/vertex.spvasm" || true)
fragment=$(grep -c " OpFConvert " "$out/fragment.spvasm" || true)
if [ "$vertex" -lt 1 ] || [ "$fragment" -lt 3 ]; then
	echo "FAIL: expected conversions at the interface, found $vertex in the vertex and $fragment in the fragment function"
	fail=1
fi
if ! grep -q "OpDecorate %[0-9a-z_]* NoPerspective" "$out/fragment.spvasm"; then
	echo "FAIL: the no_perspective input lost its decoration"
	fail=1
fi
[ "$fail" = 0 ] && echo PASS
exit $fail
