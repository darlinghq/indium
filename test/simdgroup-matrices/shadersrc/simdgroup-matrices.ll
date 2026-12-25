; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for 8x8 simdgroup matrices and air.get_simdgroup_size. One threadgroup of 32 threads runs the
; kernel; every thread takes part in each matrix function with the same operands. %a holds 256 floats, %h 128 halves
; (the second 64 are written), %tg 64 floats of threadgroup memory. The kernel writes to %out (floats):
;   0-63     C = A * Bt + I, A = a[0..63] by rows of 8, Bt = a[64..127] loaded transposed (rows of 8), I = diag(1)
;   64-127   A stored transposed
;   128-191  the 8x8 block of a viewed as rows of 16 elements, from row 2, column 1
;   192-255  A through threadgroup memory
;   256+t    air.get_simdgroup_size of thread t
;   288+t    [[threads_per_simdgroup]] of thread t
;   320+t    [[thread_index_in_simdgroup]] of thread t
;   352+2t   the two elements thread t holds of A (thread_elements)
; and to h[64..127]: H * F + H, H = h[0..63] by rows of 8, F filled with 1.0.
; See README.md for how this becomes simdgroup-matrices.metallib.

source_filename = "simdgroup-matrices"
target triple = "air64-apple-macosx14.0.0"

declare <64 x float> @air.simdgroup_matrix_8x8_load.v64f32.p1f32(ptr addrspace(1), <2 x i64>, <2 x i64>, <2 x i64>)
declare <64 x float> @air.simdgroup_matrix_8x8_load.v64f32.p3f32(ptr addrspace(3), <2 x i64>, <2 x i64>, <2 x i64>)
declare <64 x half> @air.simdgroup_matrix_8x8_load.v64f16.p1f16(ptr addrspace(1), <2 x i64>, <2 x i64>, <2 x i64>)
declare void @air.simdgroup_matrix_8x8_store.v64f32.p1f32(<64 x float>, ptr addrspace(1), <2 x i64>, <2 x i64>, <2 x i64>)
declare void @air.simdgroup_matrix_8x8_store.v64f32.p3f32(<64 x float>, ptr addrspace(3), <2 x i64>, <2 x i64>, <2 x i64>)
declare void @air.simdgroup_matrix_8x8_store.v64f16.p1f16(<64 x half>, ptr addrspace(1), <2 x i64>, <2 x i64>, <2 x i64>)
declare <64 x float> @air.simdgroup_matrix_8x8_init_diag.v64f32.f32(float)
declare <64 x half> @air.simdgroup_matrix_8x8_init_filled.v64f16.f16(half)
declare <64 x float> @air.simdgroup_matrix_8x8_multiply_accumulate.v64f32.v64f32.v64f32.v64f32(<64 x float>, <64 x float>, <64 x float>)
declare <64 x half> @air.simdgroup_matrix_8x8_multiply_accumulate.v64f16.v64f16.v64f16.v64f16(<64 x half>, <64 x half>, <64 x half>)
declare i16 @air.get_simdgroup_size.i16()

define void @simdgroup_matrices(ptr addrspace(1) %a, ptr addrspace(1) %h, ptr addrspace(1) %out, ptr addrspace(3) %tg, i32 %t, i32 %size, i32 %lane) {
entry:
  %A = call <64 x float> @air.simdgroup_matrix_8x8_load.v64f32.p1f32(ptr addrspace(1) %a, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 1, i64 8>, <2 x i64> zeroinitializer)
  %a64 = getelementptr inbounds float, ptr addrspace(1) %a, i64 64
  %Bt = call <64 x float> @air.simdgroup_matrix_8x8_load.v64f32.p1f32(ptr addrspace(1) %a64, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 8, i64 1>, <2 x i64> zeroinitializer)
  %I = call <64 x float> @air.simdgroup_matrix_8x8_init_diag.v64f32.f32(float 1.000000e+00)
  %C = call <64 x float> @air.simdgroup_matrix_8x8_multiply_accumulate.v64f32.v64f32.v64f32.v64f32(<64 x float> %A, <64 x float> %Bt, <64 x float> %I)
  call void @air.simdgroup_matrix_8x8_store.v64f32.p1f32(<64 x float> %C, ptr addrspace(1) %out, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 1, i64 8>, <2 x i64> zeroinitializer)
  %o64 = getelementptr inbounds float, ptr addrspace(1) %out, i64 64
  call void @air.simdgroup_matrix_8x8_store.v64f32.p1f32(<64 x float> %A, ptr addrspace(1) %o64, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 8, i64 1>, <2 x i64> zeroinitializer)
  %W = call <64 x float> @air.simdgroup_matrix_8x8_load.v64f32.p1f32(ptr addrspace(1) %a, <2 x i64> <i64 8, i64 16>, <2 x i64> <i64 1, i64 16>, <2 x i64> <i64 1, i64 2>)
  %o128 = getelementptr inbounds float, ptr addrspace(1) %out, i64 128
  call void @air.simdgroup_matrix_8x8_store.v64f32.p1f32(<64 x float> %W, ptr addrspace(1) %o128, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 1, i64 8>, <2 x i64> zeroinitializer)
  call void @air.simdgroup_matrix_8x8_store.v64f32.p3f32(<64 x float> %A, ptr addrspace(3) %tg, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 1, i64 8>, <2 x i64> zeroinitializer)
  %T = call <64 x float> @air.simdgroup_matrix_8x8_load.v64f32.p3f32(ptr addrspace(3) %tg, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 1, i64 8>, <2 x i64> zeroinitializer)
  %o192 = getelementptr inbounds float, ptr addrspace(1) %out, i64 192
  call void @air.simdgroup_matrix_8x8_store.v64f32.p1f32(<64 x float> %T, ptr addrspace(1) %o192, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 1, i64 8>, <2 x i64> zeroinitializer)

  %H = call <64 x half> @air.simdgroup_matrix_8x8_load.v64f16.p1f16(ptr addrspace(1) %h, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 1, i64 8>, <2 x i64> zeroinitializer)
  %F = call <64 x half> @air.simdgroup_matrix_8x8_init_filled.v64f16.f16(half 0xH3C00)
  %H2 = call <64 x half> @air.simdgroup_matrix_8x8_multiply_accumulate.v64f16.v64f16.v64f16.v64f16(<64 x half> %H, <64 x half> %F, <64 x half> %H)
  %h64 = getelementptr inbounds half, ptr addrspace(1) %h, i64 64
  call void @air.simdgroup_matrix_8x8_store.v64f16.p1f16(<64 x half> %H2, ptr addrspace(1) %h64, <2 x i64> <i64 8, i64 8>, <2 x i64> <i64 1, i64 8>, <2 x i64> zeroinitializer)

  %t64 = zext i32 %t to i64
  %sg = call i16 @air.get_simdgroup_size.i16()
  %sgf = uitofp i16 %sg to float
  %i256 = add i64 %t64, 256
  %p256 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %i256
  store float %sgf, ptr addrspace(1) %p256, align 4
  %sizef = uitofp i32 %size to float
  %i288 = add i64 %t64, 288
  %p288 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %i288
  store float %sizef, ptr addrspace(1) %p288, align 4
  %lanef = uitofp i32 %lane to float
  %i320 = add i64 %t64, 320
  %p320 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %i320
  store float %lanef, ptr addrspace(1) %p320, align 4
  %e0 = extractelement <64 x float> %A, i64 0
  %e1 = extractelement <64 x float> %A, i64 1
  %t2 = shl i64 %t64, 1
  %i352 = add i64 %t2, 352
  %p352 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %i352
  store float %e0, ptr addrspace(1) %p352, align 4
  %i353 = add i64 %t2, 353
  %p353 = getelementptr inbounds float, ptr addrspace(1) %out, i64 %i353
  store float %e1, ptr addrspace(1) %p353, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @simdgroup_matrices, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8, !9, !10, !11}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"a"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 2, !"air.arg_type_align_size", i32 2, !"air.arg_type_name", !"half", !"air.arg_name", !"h"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"out"}
!8 = !{i32 3, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 3, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"tg"}
!9 = !{i32 4, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"t"}
!10 = !{i32 5, !"air.threads_per_simdgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"size"}
!11 = !{i32 6, !"air.thread_index_in_simdgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"lane"}
