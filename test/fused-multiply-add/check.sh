#!/bin/bash
# Copyright (C) 2026 Lubos Dolezel
# usage: check.sh <fused-multiply-add module> <outdir>
set -eu
module=$1
out=$2
mkdir -p "$out"
"$module" "$out/fused-multiply-add.spv"
spirv-val --target-env vulkan1.3 "$out/fused-multiply-add.spv"
spirv-dis "$out/fused-multiply-add.spv" > "$out/fused-multiply-add.spvasm"
# each of the four intrinsic calls becomes one GLSL.std.450 Fma
fma=$(grep -c "OpExtInst.* Fma " "$out/fused-multiply-add.spvasm" || true)
if [ "$fma" != 4 ]; then
	echo "FAIL: expected 4 Fma, found $fma"
	exit 1
fi
echo PASS
