#!/bin/bash
# Copyright (C) 2026 Lubos Dolezel
# usage: check.sh <half-derivatives-module> <outdir>
set -eu
module=$1
out=$2
mkdir -p "$out"
for mode in derivatives instance; do
	"$module" "$mode" "$out/$mode.spv"
	spirv-val --target-env vulkan1.3 "$out/$mode.spv"
done
for op in OpDPdx OpDPdy OpFwidth; do
	spirv-dis "$out/derivatives.spv" | grep -q "$op %float"
done
spirv-dis "$out/instance.spv" | grep -q "BuiltIn InstanceIndex"
echo PASS
