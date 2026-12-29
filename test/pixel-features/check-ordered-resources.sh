#!/bin/bash
# Copyright (C) 2026 Lubos Dolezel
set -eu
native=$1
air=$2
fixture=$3
out=$4
val=$5
dis=$6
mkdir -p "$out"
status=0
"$native" "$air" "$fixture" "$out" || status=$?
for module in resources air-image air-buffer air-vertex; do
	"$val" --target-env vulkan1.3 "$out/$module.spv"
	"$dis" "$out/$module.spv" -o "$out/$module.spvasm"
done
for module in resources air-image air-buffer; do
	grep -q 'OpMemoryModel PhysicalStorageBuffer64 Vulkan' "$out/$module.spvasm"
	grep -q 'PixelInterlockOrderedEXT' "$out/$module.spvasm"
	# QueueFamily, Acquire|UniformMemory|ImageMemory|MakeVisible, and the matching release.
	awk '
		$3 == "OpConstant" && $4 == "%uint" { value[$5] = $1 }
		$1 == "OpBeginInvocationInterlockEXT" {
			if (getline <= 0 || $1 != "OpMemoryBarrier" || $2 != value[5] || $3 != value[18498]) exit 1
			++acquires
			next
		}
		$1 == "OpMemoryBarrier" {
			if ($2 != value[5] || $3 != value[10308] || getline <= 0 || $1 != "OpEndInvocationInterlockEXT") exit 1
			++releases
		}
		END { if (acquires != 1 || releases != 1) exit 1 }
	' "$out/$module.spvasm"
done
grep -q 'Aligned|NonPrivatePointer' "$out/resources.spvasm"
grep -q 'MakeTexelVisible|NonPrivateTexel' "$out/resources.spvasm"
grep -q 'MakeTexelAvailable|NonPrivateTexel' "$out/resources.spvasm"
grep -q 'OpMemoryModel PhysicalStorageBuffer64 GLSL450' "$out/air-vertex.spvasm"
exit "$status"
