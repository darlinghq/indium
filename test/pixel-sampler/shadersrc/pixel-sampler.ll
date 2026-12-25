; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for:
;
;   kernel void pixel_sample(device float* out [[buffer(0)]], texture2d<float> tex [[texture(0)]],
;                            uint id [[thread_position_in_grid]]) {
;       constexpr sampler s(coord::pixel, filter::nearest, address::clamp_to_edge);
;       out[id] = tex.sample(s, float2(float(id) + 0.5, 0.5)).x;
;   }
;
; The constant sampler is the integer-to-pointer form of its packed state: clamp_to_edge (1) for the
; S, T and R address modes, nearest filters, and bit 15 set for coordinates in texels (0x8049).
; Assemble and wrap it as test/air-ops/README.md describes, with the function kernel:pixel_sample.

source_filename = "pixel-sampler"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx10.15.0"

define void @pixel_sample(ptr addrspace(1) noalias nocapture %out, ptr addrspace(1) nocapture readonly %tex, i32 %id) local_unnamed_addr #0 {
entry:
  %idf = uitofp i32 %id to float
  %x = fadd float %idf, 5.000000e-01
  %c0 = insertelement <2 x float> undef, float %x, i64 0
  %coord = insertelement <2 x float> %c0, float 5.000000e-01, i64 1
  %sample = tail call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) nocapture readonly %tex, ptr addrspace(2) nocapture readonly inttoptr (i64 32841 to ptr addrspace(2)), <2 x float> %coord, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.000000e+00, float 0.000000e+00, i32 0)
  %texel = extractvalue { <4 x float>, i8 } %sample, 0
  %r = extractelement <4 x float> %texel, i64 0
  %idx = zext i32 %id to i64
  %p = getelementptr inbounds float, ptr addrspace(1) %out, i64 %idx
  store float %r, ptr addrspace(1) %p, align 4
  ret void
}

declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) nocapture readonly, ptr addrspace(2) nocapture readonly, <2 x float>, i1, <2 x i32>, i1, float, float, i32)

attributes #0 = { norecurse nounwind }

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 2, i32 0}
!1 = !{!"Metal", i32 2, i32 2, i32 0}
!2 = !{ptr @pixel_sample, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"tex"}
!7 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
