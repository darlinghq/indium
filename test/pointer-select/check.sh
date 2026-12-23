#!/bin/bash
# Copyright (C) 2026 Lubos Dolezel
# usage: check.sh <pointer-select module> <outdir>
set -u
module=$1
out=$2
mkdir -p "$out"
failures=0
fail() { echo "FAIL $*"; failures=$((failures + 1)); }

# a select between two addresses translates, validates and chooses between physical pointers
for shape in buffers loaded; do
	spv="$out/$shape.spv"
	if "$module" "$shape" "$spv" >"$out/$shape.log" 2>&1 &&
		spirv-val --target-env vulkan1.3 "$spv" >>"$out/$shape.log" 2>&1 &&
		spirv-dis "$spv" >"$out/$shape.spvasm" 2>>"$out/$shape.log" &&
		grep -Eq "OpSelect %_ptr_PhysicalStorageBuffer_uint " "$out/$shape.spvasm"; then
		echo "PASS $shape"
	else
		fail "$shape: $(cat "$out/$shape.log")"
	fi
done

# a texture is no address
"$module" texture "$out/texture.spv" >/dev/null 2>"$out/texture.err"
status=$?
if [ "$status" -eq 1 ] && grep -qF "select operand is not a physical buffer address" "$out/texture.err"; then
	echo "PASS texture refused"
else
	fail "texture exit $status: $(cat "$out/texture.err")"
fi

echo "$failures failures"
[ "$failures" -eq 0 ]
