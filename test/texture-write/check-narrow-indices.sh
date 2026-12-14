#!/bin/sh
# Copyright (C) 2026 Lubos Dolezel
set -eu

translator=$1
output=$2
here=$(dirname "$0")
mkdir -p "$output"

"$translator" "$here/narrow-texel-indices.metallib" "$output/narrow-texel-indices.spv"
spirv-val --target-env vulkan1.3 "$output/narrow-texel-indices.spv"
spirv-dis "$output/narrow-texel-indices.spv" > "$output/narrow-texel-indices.spvasm"

assembly="$output/narrow-texel-indices.spvasm"
grep -q 'OpUConvert %v2uint ' "$assembly"
grep -q 'OpUConvert %uint ' "$assembly"
grep -q 'OpImageRead ' "$assembly"
grep -q 'OpImageWrite ' "$assembly"
grep -q 'OpImageFetch .* Lod ' "$assembly"
