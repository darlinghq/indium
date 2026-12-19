; Copyright (C) 2026 Darling Developers
;
; Hand-written AIR for the nonuniform-air-dispatch test. Every kernel marks the slot of its own thread in the
; grid with a value that is not the poison the test starts the buffer with, so a thread that runs beyond the grid
; leaves a mark where none belongs or past the end of what the buffer holds:
;   mark1D       out[x]                = x + 1
;   mark2D       out[y * 5 + x]        = 1 + y * 10 + x
;   mark3D       out[z * 15 + y * 5 + x] = 1 + z * 100 + y * 10 + x
;   mark_branch  out[x]                = x + 1 for even x and x + 101 for odd x, through a conditional branch
;                in the entry block, so the code after the grid check has a block of its own to branch from
;   mark_barrier out[x]                = x + 1, after a threadgroup barrier
;   mark_grid_size out[x]              = the x size of the grid the kernel reports as its [[threads_per_grid]]
; See README.md for how this becomes nonuniform-air-dispatch.metallib.

source_filename = "nonuniform-air-dispatch"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx10.15.0"

define void @mark1D(ptr addrspace(1) noalias nocapture %out, <3 x i32> %gid) local_unnamed_addr #0 {
entry:
  %x = extractelement <3 x i32> %gid, i32 0
  %v = add i32 %x, 1
  %i = zext i32 %x to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %i
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

define void @mark2D(ptr addrspace(1) noalias nocapture %out, <3 x i32> %gid) local_unnamed_addr #0 {
entry:
  %x = extractelement <3 x i32> %gid, i32 0
  %y = extractelement <3 x i32> %gid, i32 1
  %row = mul i32 %y, 5
  %slot = add i32 %row, %x
  %ten = mul i32 %y, 10
  %v0 = add i32 %ten, %x
  %v = add i32 %v0, 1
  %i = zext i32 %slot to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %i
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

define void @mark3D(ptr addrspace(1) noalias nocapture %out, <3 x i32> %gid) local_unnamed_addr #0 {
entry:
  %x = extractelement <3 x i32> %gid, i32 0
  %y = extractelement <3 x i32> %gid, i32 1
  %z = extractelement <3 x i32> %gid, i32 2
  %plane = mul i32 %z, 15
  %row = mul i32 %y, 5
  %s0 = add i32 %plane, %row
  %slot = add i32 %s0, %x
  %hundred = mul i32 %z, 100
  %ten = mul i32 %y, 10
  %v0 = add i32 %hundred, %ten
  %v1 = add i32 %v0, %x
  %v = add i32 %v1, 1
  %i = zext i32 %slot to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %i
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

define void @mark_branch(ptr addrspace(1) noalias nocapture %out, <3 x i32> %gid) local_unnamed_addr #0 {
entry:
  %x = extractelement <3 x i32> %gid, i32 0
  %i = zext i32 %x to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %i
  %low = and i32 %x, 1
  %odd = icmp ne i32 %low, 0
  br i1 %odd, label %on_odd, label %on_even

on_odd:
  %vo = add i32 %x, 101
  br label %done

on_even:
  %ve = add i32 %x, 1
  br label %done

done:
  %v = phi i32 [ %vo, %on_odd ], [ %ve, %on_even ]
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

define void @mark_barrier(ptr addrspace(1) noalias nocapture %out, <3 x i32> %gid) local_unnamed_addr #0 {
entry:
  call void @air.wg.barrier(i32 2, i32 1) #1
  %x = extractelement <3 x i32> %gid, i32 0
  %v = add i32 %x, 1
  %i = zext i32 %x to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %i
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

define void @mark_grid_size(ptr addrspace(1) noalias nocapture %out, <3 x i32> %gid, <3 x i32> %tpg) local_unnamed_addr #0 {
entry:
  %x = extractelement <3 x i32> %gid, i32 0
  %w = extractelement <3 x i32> %tpg, i32 0
  %i = zext i32 %x to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %i
  store i32 %w, ptr addrspace(1) %p, align 4
  ret void
}

declare void @air.wg.barrier(i32, i32) local_unnamed_addr #1

attributes #0 = { nounwind }
attributes #1 = { convergent nounwind }

!llvm.module.flags = !{!0}
!air.version = !{!1}
!air.language_version = !{!2}
!air.kernel = !{!100, !101, !102, !103, !104, !105}

!0 = !{i32 1, !"wchar_size", i32 4}
!1 = !{i32 2, i32 4, i32 0}
!2 = !{!"Metal", i32 2, i32 4, i32 0}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"gid"}
!7 = !{i32 2, !"air.threads_per_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"tpg"}
!8 = !{!5, !6, !7}
!100 = !{ptr @mark1D, !3, !4}
!101 = !{ptr @mark2D, !3, !4}
!102 = !{ptr @mark3D, !3, !4}
!103 = !{ptr @mark_branch, !3, !4}
!104 = !{ptr @mark_barrier, !3, !4}
!105 = !{ptr @mark_grid_size, !3, !8}
