#!/bin/bash
# Copyright (C) 2026 Lubos Dolezel
set -eu
module=$1
out=$2
mkdir -p "$out"
for mode in bary2 bary3 bary-no-perspective ordered; do
	"$module" "$mode" "$out/$mode.spv"
	spirv-val --target-env vulkan1.3 "$out/$mode.spv"
done
spirv-dis "$out/bary2.spv" | grep -q "BuiltIn BaryCoordKHR"
spirv-dis "$out/bary3.spv" | grep -q "OpFSub %float %float_1"
spirv-dis "$out/bary-no-perspective.spv" | grep -q "BuiltIn BaryCoordNoPerspKHR"
test "$(spirv-dis "$out/ordered.spv" | grep -c OpBeginInvocationInterlockEXT)" -eq 1
test "$(spirv-dis "$out/ordered.spv" | grep -c OpEndInvocationInterlockEXT)" -eq 1
spirv-dis "$out/ordered.spv" | grep -q PixelInterlockOrderedEXT
echo PASS
