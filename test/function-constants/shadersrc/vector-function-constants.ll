; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for function constants of vector types:
;
;   constant float2 f2 [[function_constant(0)]];
;   constant ushort3 u3 [[function_constant(1)]];
;   constant uint4 i4 [[function_constant(2)]];
;   constant bool2 b2 [[function_constant(3)]];
;   constant half4 h4 [[function_constant(4)]];
;
; The kernel writes the components to its output, one 32-bit word each: f2 and h4 (widened) as floats, u3
; zero-extended, i4 as is and b2 as 0 or 1.
; llvm-as-19 vector-function-constants.ll -o vector.air
; python3 test/air-ops/make-metallib.py vector.air vector-function-constants.metallib kernel:vector_constants

source_filename = "vector-function-constants"
target triple = "air64-apple-macosx14.0.0"

@f2 = internal addrspace(2) global <2 x float> zeroinitializer, align 8
@u3 = internal addrspace(2) global <3 x i16> zeroinitializer, align 8
@i4 = internal addrspace(2) global <4 x i32> zeroinitializer, align 16
@b2 = internal addrspace(2) global <2 x i8> zeroinitializer, align 2
@h4 = internal addrspace(2) global <4 x half> zeroinitializer, align 8

define void @vector_constants(ptr addrspace(1) %output) {
  %f = load <2 x float>, ptr addrspace(2) @f2, align 8
  %f0 = extractelement <2 x float> %f, i32 0
  %f1 = extractelement <2 x float> %f, i32 1
  store float %f0, ptr addrspace(1) %output, align 4
  %o1 = getelementptr float, ptr addrspace(1) %output, i64 1
  store float %f1, ptr addrspace(1) %o1, align 4

  %u = load <3 x i16>, ptr addrspace(2) @u3, align 8
  %uw = zext <3 x i16> %u to <3 x i32>
  %u0 = extractelement <3 x i32> %uw, i32 0
  %u1 = extractelement <3 x i32> %uw, i32 1
  %u2 = extractelement <3 x i32> %uw, i32 2
  %o2 = getelementptr i32, ptr addrspace(1) %output, i64 2
  store i32 %u0, ptr addrspace(1) %o2, align 4
  %o3 = getelementptr i32, ptr addrspace(1) %output, i64 3
  store i32 %u1, ptr addrspace(1) %o3, align 4
  %o4 = getelementptr i32, ptr addrspace(1) %output, i64 4
  store i32 %u2, ptr addrspace(1) %o4, align 4

  %i = load <4 x i32>, ptr addrspace(2) @i4, align 16
  %o5 = getelementptr i32, ptr addrspace(1) %output, i64 5
  store <4 x i32> %i, ptr addrspace(1) %o5, align 4

  %b = load <2 x i8>, ptr addrspace(2) @b2, align 2
  %bw = zext <2 x i8> %b to <2 x i32>
  %b0 = extractelement <2 x i32> %bw, i32 0
  %b1 = extractelement <2 x i32> %bw, i32 1
  %o9 = getelementptr i32, ptr addrspace(1) %output, i64 9
  store i32 %b0, ptr addrspace(1) %o9, align 4
  %o10 = getelementptr i32, ptr addrspace(1) %output, i64 10
  store i32 %b1, ptr addrspace(1) %o10, align 4

  %h = load <4 x half>, ptr addrspace(2) @h4, align 8
  %hw = fpext <4 x half> %h to <4 x float>
  %o11 = getelementptr float, ptr addrspace(1) %output, i64 11
  store <4 x float> %hw, ptr addrspace(1) %o11, align 4
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @vector_constants, !1, !2}
!1 = !{}
!2 = !{!3}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_name", !"int", !"air.arg_name", !"output"}
!air.function_constants = !{!4, !5, !6, !7, !8}
!4 = !{ptr addrspace(2) @f2, !"float2", !"f2", i32 0}
!5 = !{ptr addrspace(2) @u3, !"ushort3", !"u3", i32 1}
!6 = !{ptr addrspace(2) @i4, !"uint4", !"i4", i32 2}
!7 = !{ptr addrspace(2) @b2, !"bool2", !"b2", i32 3}
!8 = !{ptr addrspace(2) @h4, !"half4", !"h4", i32 4}
