; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR with vectors of one component, which LLVM allows and SPIR-V does not: built with insertelement,
; computed on, widened and narrowed with shufflevector, read with extractelement and reinterpreted with bitcast.
; The input holds 2.0, 10.0 and 20.0; the kernel stores 23.5, 13.5, 3.5 and 23.5 as floats and the bits of 3.5
; and 2.0 as integers (see one-component-vectors.cpp).
;
; Assemble and wrap it as README.md describes.

source_filename = "one-component-vectors"
target triple = "air64-apple-macosx14.0.0"

define void @one(ptr addrspace(1) %in, ptr addrspace(1) %out, ptr addrspace(1) %outBits) {
entry:
  %x = load float, ptr addrspace(1) %in, align 4
  %v = insertelement <1 x float> poison, float %x, i32 0
  %w = fadd <1 x float> %v, <float 1.500000e+00>
  %s = shufflevector <1 x float> %w, <1 x float> poison, <2 x i32> zeroinitializer
  %pin = getelementptr inbounds float, ptr addrspace(1) %in, i64 1
  %y = load <2 x float>, ptr addrspace(1) %pin, align 4
  %sum = fadd <2 x float> %s, %y
  %t = shufflevector <2 x float> %sum, <2 x float> poison, <1 x i32> <i32 1>
  %e = extractelement <1 x float> %t, i32 0
  store float %e, ptr addrspace(1) %out, align 4
  %e2 = extractelement <2 x float> %sum, i32 0
  %o1 = getelementptr inbounds float, ptr addrspace(1) %out, i64 1
  store float %e2, ptr addrspace(1) %o1, align 4
  %pair = shufflevector <1 x float> %w, <1 x float> %t, <2 x i32> <i32 0, i32 1>
  %o2 = getelementptr inbounds float, ptr addrspace(1) %out, i64 2
  store <2 x float> %pair, ptr addrspace(1) %o2, align 4
  %bits = bitcast <1 x float> %w to <1 x i32>
  %b0 = extractelement <1 x i32> %bits, i32 0
  store i32 %b0, ptr addrspace(1) %outBits, align 4
  %xbits = bitcast float %x to <1 x i32>
  %b1 = extractelement <1 x i32> %xbits, i64 0
  %ob1 = getelementptr inbounds i32, ptr addrspace(1) %outBits, i64 1
  store i32 %b1, ptr addrspace(1) %ob1, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @one, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"in"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"outBits"}
