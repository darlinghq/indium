; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for simdgroup and quad-group functions of vectors, and simd_is_first. One threadgroup of four
; threads runs the kernel, so the four threads are the only active lanes of their simdgroup and form one
; quad-group. Thread t (its lane l) writes 16 words to out[t * 16]:
;   0-3   quad_shuffle(float4(l, l + 0.5, -l, 2l), 0)       (lane 0's vector)
;   4-7   quad_shuffle_down(float4(...), 1)                  (the next lane's, lane 3 keeps its own)
;   8-9   simd_xor(uint2(l + 1, 16 << l))                    (over the four lanes)
;   10-11 simd_sum(float2(l, 10l))
;   12-13 quad_shuffle_xor(half2(l, -l), 1), widened to floats
;   14    simd_is_first() as 0 or 1
;   15    simd_max(int2(l, -l)).y
; See README.md for how this becomes simd-vectors.metallib.

source_filename = "simd-vectors"
target triple = "air64-apple-macosx14.0.0"

declare <4 x float> @air.quad_shuffle.v4f32(<4 x float>, i16)
declare <4 x float> @air.quad_shuffle_down.v4f32(<4 x float>, i16)
declare <2 x i32> @air.simd_xor.u.v2i32(<2 x i32>)
declare <2 x float> @air.simd_sum.v2f32(<2 x float>)
declare <2 x half> @air.quad_shuffle_xor.v2f16(<2 x half>, i16)
declare i1 @air.simd_is_first()
declare <2 x i32> @air.simd_max.s.v2i32(<2 x i32>)

define void @simd_vectors(ptr addrspace(1) %out, i32 %t, i32 %lane) {
entry:
  %lf = uitofp i32 %lane to float
  %lh = fadd float %lf, 5.000000e-01
  %ln = fneg float %lf
  %l2 = fmul float %lf, 2.000000e+00
  %v0 = insertelement <4 x float> poison, float %lf, i32 0
  %v1 = insertelement <4 x float> %v0, float %lh, i32 1
  %v2 = insertelement <4 x float> %v1, float %ln, i32 2
  %v = insertelement <4 x float> %v2, float %l2, i32 3
  %q0 = call <4 x float> @air.quad_shuffle.v4f32(<4 x float> %v, i16 0)
  %q1 = call <4 x float> @air.quad_shuffle_down.v4f32(<4 x float> %v, i16 1)
  %base64 = zext i32 %t to i64
  %base = mul i64 %base64, 16
  %p0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %base
  store <4 x float> %q0, ptr addrspace(1) %p0, align 4
  %b4 = add i64 %base, 4
  %p4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %b4
  store <4 x float> %q1, ptr addrspace(1) %p4, align 4

  %u0 = add i32 %lane, 1
  %u1 = shl i32 16, %lane
  %ua = insertelement <2 x i32> poison, i32 %u0, i32 0
  %u = insertelement <2 x i32> %ua, i32 %u1, i32 1
  %x = call <2 x i32> @air.simd_xor.u.v2i32(<2 x i32> %u)
  %b8 = add i64 %base, 8
  %p8 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %b8
  store <2 x i32> %x, ptr addrspace(1) %p8, align 4

  %l10 = fmul float %lf, 1.000000e+01
  %fa = insertelement <2 x float> poison, float %lf, i32 0
  %f = insertelement <2 x float> %fa, float %l10, i32 1
  %sum = call <2 x float> @air.simd_sum.v2f32(<2 x float> %f)
  %b10 = add i64 %base, 10
  %p10 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %b10
  store <2 x float> %sum, ptr addrspace(1) %p10, align 4

  %hl = fptrunc float %lf to half
  %hn = fneg half %hl
  %ha = insertelement <2 x half> poison, half %hl, i32 0
  %h = insertelement <2 x half> %ha, half %hn, i32 1
  %hx = call <2 x half> @air.quad_shuffle_xor.v2f16(<2 x half> %h, i16 1)
  %hw = fpext <2 x half> %hx to <2 x float>
  %b12 = add i64 %base, 12
  %p12 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %b12
  store <2 x float> %hw, ptr addrspace(1) %p12, align 4

  %first = call i1 @air.simd_is_first()
  %firstw = zext i1 %first to i32
  %b14 = add i64 %base, 14
  %p14 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %b14
  store i32 %firstw, ptr addrspace(1) %p14, align 4

  %neg = sub i32 0, %lane
  %ma = insertelement <2 x i32> poison, i32 %lane, i32 0
  %m = insertelement <2 x i32> %ma, i32 %neg, i32 1
  %mx = call <2 x i32> @air.simd_max.s.v2i32(<2 x i32> %m)
  %my = extractelement <2 x i32> %mx, i32 1
  %b15 = add i64 %base, 15
  %p15 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %b15
  store i32 %my, ptr addrspace(1) %p15, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @simd_vectors, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.thread_position_in_threadgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"t"}
!7 = !{i32 2, !"air.thread_index_in_simdgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"lane"}
