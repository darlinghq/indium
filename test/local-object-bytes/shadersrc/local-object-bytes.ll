; Copyright (C) 2026 Lubos Dolezel
;
; Kernels that write a local object through its declared type and read it back through another one, as C++ code that
; reinterprets an object's storage does. Each reads its inputs from %in (constant) and writes the words it read back
; to %out (device). %in holds the words 0x44332211, 0x40003C00 (the halves 1.0 and 2.0), 0x3FC00000 (1.5f) and 0. The
; objects are written at an index read from in[3] (0), so that they stay in memory rather than become SSA values.
source_filename = "local-object-bytes"
target triple = "air64-apple-macosx14.0.0"

%Mixed = type { i16, i16, float }

; out[0] = the four bytes of in[0], stored one by one into a local array of bytes and read back as one int
define void @bytes_as_int(ptr addrspace(2) %in, ptr addrspace(1) %out) {
entry:
  %kp = getelementptr inbounds i32, ptr addrspace(2) %in, i64 3
  %k = load i32, ptr addrspace(2) %kp, align 4
  %local = alloca [4 x i8], align 4
  %b0p = getelementptr inbounds i8, ptr addrspace(2) %in, i64 0
  %b1p = getelementptr inbounds i8, ptr addrspace(2) %in, i64 1
  %b2p = getelementptr inbounds i8, ptr addrspace(2) %in, i64 2
  %b3p = getelementptr inbounds i8, ptr addrspace(2) %in, i64 3
  %b0 = load i8, ptr addrspace(2) %b0p, align 1
  %b1 = load i8, ptr addrspace(2) %b1p, align 1
  %b2 = load i8, ptr addrspace(2) %b2p, align 1
  %b3 = load i8, ptr addrspace(2) %b3p, align 1
  %k1 = add i32 %k, 1
  %k2 = add i32 %k, 2
  %k3 = add i32 %k, 3
  %l0 = getelementptr inbounds [4 x i8], ptr %local, i64 0, i32 %k
  %l1 = getelementptr inbounds [4 x i8], ptr %local, i64 0, i32 %k1
  %l2 = getelementptr inbounds [4 x i8], ptr %local, i64 0, i32 %k2
  %l3 = getelementptr inbounds [4 x i8], ptr %local, i64 0, i32 %k3
  store i8 %b0, ptr %l0, align 1
  store i8 %b1, ptr %l1, align 1
  store i8 %b2, ptr %l2, align 1
  store i8 %b3, ptr %l3, align 1
  %word = load i32, ptr %local, align 4
  store i32 %word, ptr addrspace(1) %out, align 4
  ret void
}

; out[0] = the two halves of in[1], stored into a local array of two halves and read back as one int
define void @halves_as_int(ptr addrspace(2) %in, ptr addrspace(1) %out) {
entry:
  %kp = getelementptr inbounds i32, ptr addrspace(2) %in, i64 3
  %k = load i32, ptr addrspace(2) %kp, align 4
  %local = alloca [2 x half], align 4
  %h0p = getelementptr inbounds i8, ptr addrspace(2) %in, i64 4
  %h1p = getelementptr inbounds i8, ptr addrspace(2) %in, i64 6
  %h0 = load half, ptr addrspace(2) %h0p, align 2
  %h1 = load half, ptr addrspace(2) %h1p, align 2
  %k1 = add i32 %k, 1
  %m0 = getelementptr inbounds [2 x half], ptr %local, i64 0, i32 %k
  %m1 = getelementptr inbounds [2 x half], ptr %local, i64 0, i32 %k1
  store half %h0, ptr %m0, align 2
  store half %h1, ptr %m1, align 2
  %word = load i32, ptr %local, align 4
  store i32 %word, ptr addrspace(1) %out, align 4
  ret void
}

; out[0..1] = element 0 of a local array of { short, short, float } (the two shorts of in[0], the float in[2]) read back
; as two ints
define void @mixed_as_vector(ptr addrspace(2) %in, ptr addrspace(1) %out) {
entry:
  %kp = getelementptr inbounds i32, ptr addrspace(2) %in, i64 3
  %k = load i32, ptr addrspace(2) %kp, align 4
  %local = alloca [2 x %Mixed], align 4
  %s1p = getelementptr inbounds i8, ptr addrspace(2) %in, i64 2
  %fp = getelementptr inbounds i8, ptr addrspace(2) %in, i64 8
  %s0 = load i16, ptr addrspace(2) %in, align 4
  %s1 = load i16, ptr addrspace(2) %s1p, align 2
  %f = load float, ptr addrspace(2) %fp, align 4
  %m0 = getelementptr inbounds [2 x %Mixed], ptr %local, i64 0, i32 %k, i32 0
  %m1 = getelementptr inbounds [2 x %Mixed], ptr %local, i64 0, i32 %k, i32 1
  %m2 = getelementptr inbounds [2 x %Mixed], ptr %local, i64 0, i32 %k, i32 2
  store i16 %s0, ptr %m0, align 4
  store i16 %s1, ptr %m1, align 2
  store float %f, ptr %m2, align 4
  %words = load <2 x i32>, ptr %local, align 4
  store <2 x i32> %words, ptr addrspace(1) %out, align 4
  ret void
}

!air.kernel = !{!0, !10, !11}
!0 = !{ptr @bytes_as_int, !1, !2}
!10 = !{ptr @halves_as_int, !1, !2}
!11 = !{ptr @mixed_as_vector, !1, !2}
!1 = !{}
!2 = !{!3, !4}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"in"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
