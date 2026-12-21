#!/bin/bash
# Copyright (C) 2026 Lubos Dolezel
# usage: check.sh <float-min-max3 module> <outdir>
set -eu
module=$1
out=$2
mkdir -p "$out"
"$module" "$out/float-min-max3.spv"
spirv-val --target-env vulkan1.3 "$out/float-min-max3.spv"
spirv-dis "$out/float-min-max3.spv" > "$out/float-min-max3.spvasm"
# six calls: min3 and max3 are two instructions each, median3 is four (two minimums and two maximums)
fmax=$(grep -c "OpExtInst.* FMax " "$out/float-min-max3.spvasm" || true)
fmin=$(grep -c "OpExtInst.* FMin " "$out/float-min-max3.spvasm" || true)
if [ "$fmax" != 8 ] || [ "$fmin" != 8 ]; then
	echo "FAIL: expected 8 FMax and 8 FMin, found $fmax and $fmin"
	exit 1
fi
echo PASS
