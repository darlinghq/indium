; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for a kernel that calls a function declared as an undefined weak symbol in the
; air.externally_defined section, as code that a runtime may or may not provide a function for does: it tests the
; function's address first and loads the value itself when the function is not there. Thread t copies in[t] to out[t]
; through either path, and writes 1 to flags[t] where it took the call, 0 where it did not.
; See README.md for how this becomes undefined-weak-functions.metallib.

source_filename = "undefined-weak-functions"
target triple = "air64-apple-macosx14.0.0"

declare extern_weak i64 @example.optional_load.i64.p1(ptr addrspace(1)) section "air.externally_defined"

define void @guarded_call(ptr addrspace(1) noundef %in, ptr addrspace(1) noundef %out, ptr addrspace(1) noundef %flags, i32 noundef %t) {
entry:
  %t64 = zext i32 %t to i64
  %pin = getelementptr inbounds i64, ptr addrspace(1) %in, i64 %t64
  %defined = icmp ne ptr @example.optional_load.i64.p1, null
  br i1 %defined, label %call, label %plain

call:
  %called = call i64 @example.optional_load.i64.p1(ptr addrspace(1) %pin)
  br label %done

plain:
  %loaded = load i64, ptr addrspace(1) %pin, align 8
  br label %done

done:
  %value = phi i64 [ %called, %call ], [ %loaded, %plain ]
  %flag = phi i32 [ 1, %call ], [ 0, %plain ]
  %pout = getelementptr inbounds i64, ptr addrspace(1) %out, i64 %t64
  store i64 %value, ptr addrspace(1) %pout, align 8
  %pflag = getelementptr inbounds i32, ptr addrspace(1) %flags, i64 %t64
  store i32 %flag, ptr addrspace(1) %pflag, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @guarded_call, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"in"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ulong", !"air.arg_name", !"out"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"flags"}
!8 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"t"}
