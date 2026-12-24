; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for absdiff, addsat and subsat of scalars and vectors (air.abs_diff, air.add_sat, air.sub_sat),
; LLVM's saturating intrinsics (llvm.[us](add|sub).sat), llvm.memset and llvm.assume. One thread runs the kernel. It
; reads its operands from %in (32-bit words; words 32-47 are four pairs of 64-bit integers) and writes its results
; to %out in the order of the stores below, one word per lane (8 and 16-bit lanes widened, 64-bit ones as two words).
; %mem (bytes) is filled with 0xee by the host, and gets memsets; %tg is 16 bytes of threadgroup memory.
; See README.md for how this becomes integer-saturation.metallib.

source_filename = "integer-saturation"
target triple = "air64-apple-macosx14.0.0"

declare <4 x i32> @air.abs_diff.u.v4i32(<4 x i32>, <4 x i32>)
declare <4 x i32> @air.add_sat.u.v4i32(<4 x i32>, <4 x i32>)
declare <4 x i32> @air.sub_sat.u.v4i32(<4 x i32>, <4 x i32>)
declare <4 x i32> @llvm.usub.sat.v4i32(<4 x i32>, <4 x i32>)
declare <4 x i32> @llvm.uadd.sat.v4i32(<4 x i32>, <4 x i32>)
declare <3 x i32> @air.abs_diff.s.v3i32(<3 x i32>, <3 x i32>)
declare <3 x i32> @air.add_sat.s.v3i32(<3 x i32>, <3 x i32>)
declare <3 x i32> @air.sub_sat.s.v3i32(<3 x i32>, <3 x i32>)
declare <3 x i32> @llvm.sadd.sat.v3i32(<3 x i32>, <3 x i32>)
declare <3 x i32> @llvm.ssub.sat.v3i32(<3 x i32>, <3 x i32>)
declare <2 x i8> @air.abs_diff.s.v2i8(<2 x i8>, <2 x i8>)
declare <2 x i8> @air.add_sat.s.v2i8(<2 x i8>, <2 x i8>)
declare <2 x i8> @air.sub_sat.u.v2i8(<2 x i8>, <2 x i8>)
declare <3 x i16> @air.abs_diff.u.v3i16(<3 x i16>, <3 x i16>)
declare <3 x i16> @air.sub_sat.u.v3i16(<3 x i16>, <3 x i16>)
declare <3 x i16> @llvm.ssub.sat.v3i16(<3 x i16>, <3 x i16>)
declare <4 x i64> @air.abs_diff.s.v4i64(<4 x i64>, <4 x i64>)
declare <4 x i64> @llvm.sadd.sat.v4i64(<4 x i64>, <4 x i64>)
declare i32 @llvm.usub.sat.i32(i32, i32)
declare void @llvm.memset.p1.i64(ptr addrspace(1), i8, i64, i1)
declare void @llvm.memset.p3.i64(ptr addrspace(3), i8, i64, i1)
declare void @llvm.assume(i1)

define void @integer_saturation(ptr addrspace(1) %in, ptr addrspace(1) %out, ptr addrspace(1) %mem, ptr addrspace(3) %tg) {
entry:
  %ux = load <4 x i32>, ptr addrspace(1) %in, align 4
  %p4 = getelementptr inbounds i32, ptr addrspace(1) %in, i64 4
  %uy = load <4 x i32>, ptr addrspace(1) %p4, align 4
  %u0 = call <4 x i32> @air.abs_diff.u.v4i32(<4 x i32> %ux, <4 x i32> %uy)
  %u1 = call <4 x i32> @air.add_sat.u.v4i32(<4 x i32> %ux, <4 x i32> %uy)
  %u2 = call <4 x i32> @air.sub_sat.u.v4i32(<4 x i32> %ux, <4 x i32> %uy)
  %u3 = call <4 x i32> @llvm.usub.sat.v4i32(<4 x i32> %uy, <4 x i32> %ux)
  %u4 = call <4 x i32> @llvm.uadd.sat.v4i32(<4 x i32> %uy, <4 x i32> %ux)
  %q0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 0
  store <4 x i32> %u0, ptr addrspace(1) %q0, align 4
  %q4 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 4
  store <4 x i32> %u1, ptr addrspace(1) %q4, align 4
  %q8 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 8
  store <4 x i32> %u2, ptr addrspace(1) %q8, align 4
  %q12 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 12
  store <4 x i32> %u3, ptr addrspace(1) %q12, align 4
  %q16 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 16
  store <4 x i32> %u4, ptr addrspace(1) %q16, align 4

  %p8 = getelementptr inbounds i32, ptr addrspace(1) %in, i64 8
  %sx = load <3 x i32>, ptr addrspace(1) %p8, align 4
  %p11 = getelementptr inbounds i32, ptr addrspace(1) %in, i64 11
  %sy = load <3 x i32>, ptr addrspace(1) %p11, align 4
  %s0 = call <3 x i32> @air.abs_diff.s.v3i32(<3 x i32> %sx, <3 x i32> %sy)
  %s1 = call <3 x i32> @air.add_sat.s.v3i32(<3 x i32> %sx, <3 x i32> %sy)
  %s2 = call <3 x i32> @air.sub_sat.s.v3i32(<3 x i32> %sx, <3 x i32> %sy)
  %s3 = call <3 x i32> @llvm.sadd.sat.v3i32(<3 x i32> %sy, <3 x i32> %sx)
  %s4 = call <3 x i32> @llvm.ssub.sat.v3i32(<3 x i32> %sy, <3 x i32> %sx)
  %q20 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 20
  store <3 x i32> %s0, ptr addrspace(1) %q20, align 4
  %q23 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 23
  store <3 x i32> %s1, ptr addrspace(1) %q23, align 4
  %q26 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 26
  store <3 x i32> %s2, ptr addrspace(1) %q26, align 4
  %q29 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 29
  store <3 x i32> %s3, ptr addrspace(1) %q29, align 4
  %q32 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 32
  store <3 x i32> %s4, ptr addrspace(1) %q32, align 4

  %p14 = getelementptr inbounds i32, ptr addrspace(1) %in, i64 14
  %cw = load <2 x i32>, ptr addrspace(1) %p14, align 4
  %p16 = getelementptr inbounds i32, ptr addrspace(1) %in, i64 16
  %dw = load <2 x i32>, ptr addrspace(1) %p16, align 4
  %c = trunc <2 x i32> %cw to <2 x i8>
  %d = trunc <2 x i32> %dw to <2 x i8>
  %c0 = call <2 x i8> @air.abs_diff.s.v2i8(<2 x i8> %c, <2 x i8> %d)
  %c1 = call <2 x i8> @air.add_sat.s.v2i8(<2 x i8> %c, <2 x i8> %d)
  %c2 = call <2 x i8> @air.sub_sat.u.v2i8(<2 x i8> %c, <2 x i8> %d)
  %c0w = zext <2 x i8> %c0 to <2 x i32>
  %c1w = sext <2 x i8> %c1 to <2 x i32>
  %c2w = zext <2 x i8> %c2 to <2 x i32>
  %q35 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 35
  store <2 x i32> %c0w, ptr addrspace(1) %q35, align 4
  %q37 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 37
  store <2 x i32> %c1w, ptr addrspace(1) %q37, align 4
  %q39 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 39
  store <2 x i32> %c2w, ptr addrspace(1) %q39, align 4

  %p18 = getelementptr inbounds i32, ptr addrspace(1) %in, i64 18
  %ew = load <3 x i32>, ptr addrspace(1) %p18, align 4
  %p21 = getelementptr inbounds i32, ptr addrspace(1) %in, i64 21
  %fw = load <3 x i32>, ptr addrspace(1) %p21, align 4
  %e = trunc <3 x i32> %ew to <3 x i16>
  %f = trunc <3 x i32> %fw to <3 x i16>
  %e0 = call <3 x i16> @air.abs_diff.u.v3i16(<3 x i16> %e, <3 x i16> %f)
  %e1 = call <3 x i16> @air.sub_sat.u.v3i16(<3 x i16> %e, <3 x i16> %f)
  %e2 = call <3 x i16> @llvm.ssub.sat.v3i16(<3 x i16> %e, <3 x i16> %f)
  %e0w = zext <3 x i16> %e0 to <3 x i32>
  %e1w = zext <3 x i16> %e1 to <3 x i32>
  %e2w = sext <3 x i16> %e2 to <3 x i32>
  %q41 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 41
  store <3 x i32> %e0w, ptr addrspace(1) %q41, align 4
  %q44 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 44
  store <3 x i32> %e1w, ptr addrspace(1) %q44, align 4
  %q47 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 47
  store <3 x i32> %e2w, ptr addrspace(1) %q47, align 4

  %p32 = getelementptr inbounds i32, ptr addrspace(1) %in, i64 32
  %gx = load <4 x i64>, ptr addrspace(1) %p32, align 8
  %p40 = getelementptr inbounds i32, ptr addrspace(1) %in, i64 40
  %gy = load <4 x i64>, ptr addrspace(1) %p40, align 8
  %g0 = call <4 x i64> @air.abs_diff.s.v4i64(<4 x i64> %gx, <4 x i64> %gy)
  %g1 = call <4 x i64> @llvm.sadd.sat.v4i64(<4 x i64> %gx, <4 x i64> %gy)
  %q50 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 50
  store <4 x i64> %g0, ptr addrspace(1) %q50, align 8
  %q58 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 58
  store <4 x i64> %g1, ptr addrspace(1) %q58, align 8

  %x0 = extractelement <4 x i32> %ux, i32 0
  %y0 = extractelement <4 x i32> %uy, i32 0
  %small = icmp ult i32 %x0, 1000000
  call void @llvm.assume(i1 %small)
  %h0 = call i32 @llvm.usub.sat.i32(i32 %x0, i32 %y0)
  %q66 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 66
  store i32 %h0, ptr addrspace(1) %q66, align 4

  ; memsets: 7 bytes of in[0]'s low byte from byte 1, 32 zero bytes from byte 16, 12 bytes of 0x5a from byte 48
  %byte = trunc i32 %x0 to i8
  %m1 = getelementptr inbounds i8, ptr addrspace(1) %mem, i64 1
  call void @llvm.memset.p1.i64(ptr addrspace(1) %m1, i8 %byte, i64 7, i1 false)
  %m16 = getelementptr inbounds i8, ptr addrspace(1) %mem, i64 16
  call void @llvm.memset.p1.i64(ptr addrspace(1) align 4 %m16, i8 0, i64 32, i1 false)
  %m48 = getelementptr inbounds i8, ptr addrspace(1) %mem, i64 48
  call void @llvm.memset.p1.i64(ptr addrspace(1) align 4 %m48, i8 90, i64 12, i1 false)
  ; threadgroup memory: 16 bytes of 0x3f, read back as four words
  call void @llvm.memset.p3.i64(ptr addrspace(3) align 4 %tg, i8 63, i64 16, i1 false)
  %tv = load <4 x i32>, ptr addrspace(3) %tg, align 4
  %q67 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 67
  store <4 x i32> %tv, ptr addrspace(1) %q67, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @integer_saturation, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"in"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 1, !"air.arg_type_align_size", i32 1, !"air.arg_type_name", !"uchar", !"air.arg_name", !"mem"}
!8 = !{i32 3, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 3, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"tg"}
