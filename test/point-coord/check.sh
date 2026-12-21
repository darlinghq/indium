#!/bin/bash
# Copyright (C) 2026 Lubos Dolezel
# usage: check.sh <point-coord-module> <outdir>
set -eu
module=$1
out=$2
mkdir -p "$out"
"$module" float2 "$out/point-coord.spv"
spirv-val --target-env vulkan1.3 "$out/point-coord.spv"
# the coordinate must be read from the PointCoord built-in
spirv-dis "$out/point-coord.spv" | grep -q "BuiltIn PointCoord"
# a point coordinate that is not a float2 is refused
for mode in float3 scalar; do
	if "$module" "$mode" "$out/point-coord-$mode.spv" 2> /dev/null; then
		echo "FAIL: $mode point_coord was accepted"
		exit 1
	fi
done
echo PASS
