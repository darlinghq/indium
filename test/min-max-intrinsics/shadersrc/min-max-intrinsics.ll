; Copyright (C) 2026 Lubos Dolezel
;
; A kernel that applies the LLVM minimum, maximum and absolute value intrinsics to operands read from buffers and
; stores the results:
;   floats: pairs (a, b) at fin[2 i], fin[2 i + 1] for i = 0..3; for each pair, fout[6 i + k] is minnum, maxnum,
;     minimum, maximum, minimumnum, maximumnum for k = 0..5
;   halves: a = hin[0..1], b = hin[2..3] as <2 x half>; hout[0..7] are minnum, maxnum, minimum, maximum of them
;   integers: iout[0..4] are smin, smax, umin, umax and abs of iin[0], iin[1] (i32), and sout[0..4] the same of
;     sin[0], sin[1] (i16)
source_filename = "min-max-intrinsics"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx14.0.0"

declare float @llvm.minnum.f32(float, float)
declare float @llvm.maxnum.f32(float, float)
declare float @llvm.minimum.f32(float, float)
declare float @llvm.maximum.f32(float, float)
declare float @llvm.minimumnum.f32(float, float)
declare float @llvm.maximumnum.f32(float, float)
declare <2 x half> @llvm.minnum.v2f16(<2 x half>, <2 x half>)
declare <2 x half> @llvm.maxnum.v2f16(<2 x half>, <2 x half>)
declare <2 x half> @llvm.minimum.v2f16(<2 x half>, <2 x half>)
declare <2 x half> @llvm.maximum.v2f16(<2 x half>, <2 x half>)
declare i32 @llvm.smin.i32(i32, i32)
declare i32 @llvm.smax.i32(i32, i32)
declare i32 @llvm.umin.i32(i32, i32)
declare i32 @llvm.umax.i32(i32, i32)
declare i32 @llvm.abs.i32(i32, i1)
declare i16 @llvm.smin.i16(i16, i16)
declare i16 @llvm.smax.i16(i16, i16)
declare i16 @llvm.umin.i16(i16, i16)
declare i16 @llvm.umax.i16(i16, i16)
declare i16 @llvm.abs.i16(i16, i1)

define void @float_pair(ptr addrspace(1) %fin, ptr addrspace(1) %fout, i64 %i) {
entry:
  %ai = mul i64 %i, 2
  %bi = add i64 %ai, 1
  %pa = getelementptr inbounds float, ptr addrspace(1) %fin, i64 %ai
  %pb = getelementptr inbounds float, ptr addrspace(1) %fin, i64 %bi
  %a = load float, ptr addrspace(1) %pa, align 4
  %b = load float, ptr addrspace(1) %pb, align 4
  %o = mul i64 %i, 6
  %r0 = call float @llvm.minnum.f32(float %a, float %b)
  %r1 = call float @llvm.maxnum.f32(float %a, float %b)
  %r2 = call float @llvm.minimum.f32(float %a, float %b)
  %r3 = call float @llvm.maximum.f32(float %a, float %b)
  %r4 = call float @llvm.minimumnum.f32(float %a, float %b)
  %r5 = call float @llvm.maximumnum.f32(float %a, float %b)
  %p0 = getelementptr inbounds float, ptr addrspace(1) %fout, i64 %o
  store float %r0, ptr addrspace(1) %p0, align 4
  %p1 = getelementptr inbounds float, ptr addrspace(1) %p0, i64 1
  store float %r1, ptr addrspace(1) %p1, align 4
  %p2 = getelementptr inbounds float, ptr addrspace(1) %p0, i64 2
  store float %r2, ptr addrspace(1) %p2, align 4
  %p3 = getelementptr inbounds float, ptr addrspace(1) %p0, i64 3
  store float %r3, ptr addrspace(1) %p3, align 4
  %p4 = getelementptr inbounds float, ptr addrspace(1) %p0, i64 4
  store float %r4, ptr addrspace(1) %p4, align 4
  %p5 = getelementptr inbounds float, ptr addrspace(1) %p0, i64 5
  store float %r5, ptr addrspace(1) %p5, align 4
  ret void
}

define void @min_max(ptr addrspace(1) %fin, ptr addrspace(1) %fout, ptr addrspace(1) %hin, ptr addrspace(1) %hout, ptr addrspace(1) %iin, ptr addrspace(1) %iout, ptr addrspace(1) %sin, ptr addrspace(1) %sout) {
entry:
  call void @float_pair(ptr addrspace(1) %fin, ptr addrspace(1) %fout, i64 0)
  call void @float_pair(ptr addrspace(1) %fin, ptr addrspace(1) %fout, i64 1)
  call void @float_pair(ptr addrspace(1) %fin, ptr addrspace(1) %fout, i64 2)
  call void @float_pair(ptr addrspace(1) %fin, ptr addrspace(1) %fout, i64 3)

  %ha = load <2 x half>, ptr addrspace(1) %hin, align 4
  %phb = getelementptr inbounds half, ptr addrspace(1) %hin, i64 2
  %hb = load <2 x half>, ptr addrspace(1) %phb, align 4
  %h0 = call <2 x half> @llvm.minnum.v2f16(<2 x half> %ha, <2 x half> %hb)
  %h1 = call <2 x half> @llvm.maxnum.v2f16(<2 x half> %ha, <2 x half> %hb)
  %h2 = call <2 x half> @llvm.minimum.v2f16(<2 x half> %ha, <2 x half> %hb)
  %h3 = call <2 x half> @llvm.maximum.v2f16(<2 x half> %ha, <2 x half> %hb)
  store <2 x half> %h0, ptr addrspace(1) %hout, align 4
  %ph1 = getelementptr inbounds half, ptr addrspace(1) %hout, i64 2
  store <2 x half> %h1, ptr addrspace(1) %ph1, align 4
  %ph2 = getelementptr inbounds half, ptr addrspace(1) %hout, i64 4
  store <2 x half> %h2, ptr addrspace(1) %ph2, align 4
  %ph3 = getelementptr inbounds half, ptr addrspace(1) %hout, i64 6
  store <2 x half> %h3, ptr addrspace(1) %ph3, align 4

  %ia = load i32, ptr addrspace(1) %iin, align 4
  %pib = getelementptr inbounds i32, ptr addrspace(1) %iin, i64 1
  %ib = load i32, ptr addrspace(1) %pib, align 4
  %i0 = call i32 @llvm.smin.i32(i32 %ia, i32 %ib)
  %i1 = call i32 @llvm.smax.i32(i32 %ia, i32 %ib)
  %i2 = call i32 @llvm.umin.i32(i32 %ia, i32 %ib)
  %i3 = call i32 @llvm.umax.i32(i32 %ia, i32 %ib)
  %i4 = call i32 @llvm.abs.i32(i32 %ia, i1 false)
  store i32 %i0, ptr addrspace(1) %iout, align 4
  %pi1 = getelementptr inbounds i32, ptr addrspace(1) %iout, i64 1
  store i32 %i1, ptr addrspace(1) %pi1, align 4
  %pi2 = getelementptr inbounds i32, ptr addrspace(1) %iout, i64 2
  store i32 %i2, ptr addrspace(1) %pi2, align 4
  %pi3 = getelementptr inbounds i32, ptr addrspace(1) %iout, i64 3
  store i32 %i3, ptr addrspace(1) %pi3, align 4
  %pi4 = getelementptr inbounds i32, ptr addrspace(1) %iout, i64 4
  store i32 %i4, ptr addrspace(1) %pi4, align 4

  %sa = load i16, ptr addrspace(1) %sin, align 2
  %psb = getelementptr inbounds i16, ptr addrspace(1) %sin, i64 1
  %sb = load i16, ptr addrspace(1) %psb, align 2
  %s0 = call i16 @llvm.smin.i16(i16 %sa, i16 %sb)
  %s1 = call i16 @llvm.smax.i16(i16 %sa, i16 %sb)
  %s2 = call i16 @llvm.umin.i16(i16 %sa, i16 %sb)
  %s3 = call i16 @llvm.umax.i16(i16 %sa, i16 %sb)
  %s4 = call i16 @llvm.abs.i16(i16 %sa, i1 false)
  store i16 %s0, ptr addrspace(1) %sout, align 2
  %ps1 = getelementptr inbounds i16, ptr addrspace(1) %sout, i64 1
  store i16 %s1, ptr addrspace(1) %ps1, align 2
  %ps2 = getelementptr inbounds i16, ptr addrspace(1) %sout, i64 2
  store i16 %s2, ptr addrspace(1) %ps2, align 2
  %ps3 = getelementptr inbounds i16, ptr addrspace(1) %sout, i64 3
  store i16 %s3, ptr addrspace(1) %ps3, align 2
  %ps4 = getelementptr inbounds i16, ptr addrspace(1) %sout, i64 4
  store i16 %s4, ptr addrspace(1) %ps4, align 2
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @min_max, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5, !6, !7, !8, !9, !10}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"fin"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"fout"}
!5 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 2, !"air.arg_type_align_size", i32 2, !"air.arg_type_name", !"half", !"air.arg_name", !"hin"}
!6 = !{i32 3, !"air.buffer", !"air.location_index", i32 3, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 2, !"air.arg_type_align_size", i32 2, !"air.arg_type_name", !"half", !"air.arg_name", !"hout"}
!7 = !{i32 4, !"air.buffer", !"air.location_index", i32 4, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"int", !"air.arg_name", !"iin"}
!8 = !{i32 5, !"air.buffer", !"air.location_index", i32 5, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"int", !"air.arg_name", !"iout"}
!9 = !{i32 6, !"air.buffer", !"air.location_index", i32 6, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 2, !"air.arg_type_align_size", i32 2, !"air.arg_type_name", !"short", !"air.arg_name", !"sin"}
!10 = !{i32 7, !"air.buffer", !"air.location_index", i32 7, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 2, !"air.arg_type_align_size", i32 2, !"air.arg_type_name", !"short", !"air.arg_name", !"sout"}
