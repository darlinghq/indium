; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for samples whose operands the compiler places around the coordinates: samples of depth textures
; with the integer the compiler puts before their coordinates, with an offset only known at run time and an
; explicit level (of a 2D and of an array texture), comparing samples, and a sample with gradients and an offset.
; One thread runs the kernel; %params holds the run-time offset (two words) and the level (a float). It writes:
;   0  depth2d at texel (1, 1) moved by the run-time offset (1, -1), level from %params
;   1  depth2d at texel (1, 1) moved by the constant offset (0, 1)
;   2  depth2d_array layer 1 at texel (1, 1) moved by the run-time offset
;   3  sample_compare of depth2d at texel (1, 1) with reference 0 (the sampler compares with "less")
;   4  the same with reference 1
;   5-8  texture2d at texel (1, 1) with zero gradients and the constant offset (1, 0)
; See README.md for how this becomes sample-operands.metallib.

source_filename = "sample-operands"
target triple = "air64-apple-macosx14.0.0"

declare { float, i8 } @air.sample_depth_2d.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare { float, i8 } @air.sample_depth_2d_array.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x float>, i32, i1, <2 x i32>, i1, float, float, i32)
declare { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x float>, float, i1, <2 x i32>, i1, float, float, i32)
declare { <4 x float>, i8 } @air.sample_texture_2d_grad.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, <2 x float>, <2 x float>, float, i1, <2 x i32>, i32)

define void @sample_operands(ptr addrspace(1) %params, ptr addrspace(1) %out, ptr addrspace(1) %depth, ptr addrspace(1) %layers, ptr addrspace(1) %color, ptr addrspace(2) %s, ptr addrspace(2) %cs) {
entry:
  %offset = load <2 x i32>, ptr addrspace(1) %params, align 4
  %lp = getelementptr inbounds i32, ptr addrspace(1) %params, i64 2
  %level = load float, ptr addrspace(1) %lp, align 4
  %c = insertelement <2 x float> <float 0.000000e+00, float 3.750000e-01>, float 3.750000e-01, i32 0

  %r0 = call { float, i8 } @air.sample_depth_2d.f32(ptr addrspace(1) %depth, ptr addrspace(2) %s, i32 1, <2 x float> %c, i1 true, <2 x i32> %offset, i1 true, float %level, float 0.000000e+00, i32 0)
  %v0 = extractvalue { float, i8 } %r0, 0
  store float %v0, ptr addrspace(1) %out, align 4

  %r1 = call { float, i8 } @air.sample_depth_2d.f32(ptr addrspace(1) %depth, ptr addrspace(2) %s, i32 1, <2 x float> %c, i1 true, <2 x i32> <i32 0, i32 1>, i1 true, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v1 = extractvalue { float, i8 } %r1, 0
  %o1 = getelementptr inbounds float, ptr addrspace(1) %out, i64 1
  store float %v1, ptr addrspace(1) %o1, align 4

  %r2 = call { float, i8 } @air.sample_depth_2d_array.f32(ptr addrspace(1) %layers, ptr addrspace(2) %s, i32 1, <2 x float> %c, i32 1, i1 true, <2 x i32> %offset, i1 true, float %level, float 0.000000e+00, i32 0)
  %v2 = extractvalue { float, i8 } %r2, 0
  %o2 = getelementptr inbounds float, ptr addrspace(1) %out, i64 2
  store float %v2, ptr addrspace(1) %o2, align 4

  %r3 = call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %depth, ptr addrspace(2) %cs, i32 1, <2 x float> %c, float 0.000000e+00, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v3 = extractvalue { float, i8 } %r3, 0
  %o3 = getelementptr inbounds float, ptr addrspace(1) %out, i64 3
  store float %v3, ptr addrspace(1) %o3, align 4

  %r4 = call { float, i8 } @air.sample_compare_depth_2d.f32(ptr addrspace(1) %depth, ptr addrspace(2) %cs, i32 1, <2 x float> %c, float 1.000000e+00, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.000000e+00, float 0.000000e+00, i32 0)
  %v4 = extractvalue { float, i8 } %r4, 0
  %o4 = getelementptr inbounds float, ptr addrspace(1) %out, i64 4
  store float %v4, ptr addrspace(1) %o4, align 4

  %r5 = call { <4 x float>, i8 } @air.sample_texture_2d_grad.v4f32(ptr addrspace(1) %color, ptr addrspace(2) %s, <2 x float> %c, <2 x float> zeroinitializer, <2 x float> zeroinitializer, float 0.000000e+00, i1 true, <2 x i32> <i32 1, i32 0>, i32 0)
  %v5 = extractvalue { <4 x float>, i8 } %r5, 0
  %o5 = getelementptr inbounds float, ptr addrspace(1) %out, i64 5
  store <4 x float> %v5, ptr addrspace(1) %o5, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @sample_operands, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8, !9, !10, !11}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"int", !"air.arg_name", !"params"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!7 = !{i32 2, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"depth2d<float, sample>", !"air.arg_name", !"depth"}
!8 = !{i32 3, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", !"depth2d_array<float, sample>", !"air.arg_name", !"layers"}
!9 = !{i32 4, !"air.texture", !"air.location_index", i32 2, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"color"}
!10 = !{i32 5, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"s"}
!11 = !{i32 6, !"air.sampler", !"air.location_index", i32 1, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"cs"}
