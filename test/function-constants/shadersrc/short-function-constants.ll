; Copyright (C) 2026 Lubos Dolezel
;
; Synthetic AIR exercising the signed and unsigned 16-bit metadata tags.
; llvm-as short-function-constants.ll -o short.air
; python3 test/air-ops/make-metallib.py short.air short-function-constants.metallib kernel:short_constants

source_filename = "short-function-constants"
target triple = "air64-apple-macosx10.15.0"

@signed_value = internal addrspace(2) global i16 0, align 2
@unsigned_value = internal addrspace(2) global i16 0, align 2

define void @short_constants(ptr addrspace(1) %output) {
  %signed_bits = load i16, ptr addrspace(2) @signed_value, align 2
  %signed = sext i16 %signed_bits to i32
  store i32 %signed, ptr addrspace(1) %output, align 4
  %unsigned_bits = load i16, ptr addrspace(2) @unsigned_value, align 2
  %unsigned = zext i16 %unsigned_bits to i32
  %next = getelementptr i32, ptr addrspace(1) %output, i64 1
  store i32 %unsigned, ptr addrspace(1) %next, align 4
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @short_constants, !1, !2}
!1 = !{}
!2 = !{!3}
!3 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_name", !"int", !"air.arg_name", !"output"}
!air.function_constants = !{!4, !5}
!4 = !{ptr addrspace(2) @signed_value, !"short", !"signed_value", i32 0}
!5 = !{ptr addrspace(2) @unsigned_value, !"ushort", !"unsigned_value", i32 1}
