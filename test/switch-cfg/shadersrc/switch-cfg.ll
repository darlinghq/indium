; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for the switch-cfg test: kernels whose control flow branches with a switch instruction. Thread
; id reads in[id] and writes one result to out[id]; switch-cfg.cpp has the value each thread should write.
; See README.md for how this becomes switch-cfg.metallib.

source_filename = "switch-cfg"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx10.15.0"

; id & 3 selects 10, 20, 30 or 40 (the default); the cases meet in a phi
define void @switch_phi(ptr addrspace(1) noalias nocapture %out, ptr addrspace(1) noalias nocapture readonly %in, i32 %id) local_unnamed_addr #0 {
entry:
  %idx = zext i32 %id to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %idx
  %sel = and i32 %id, 3
  switch i32 %sel, label %other [
    i32 0, label %zero
    i32 1, label %one
    i32 2, label %two
  ]
zero:
  br label %done
one:
  br label %done
two:
  br label %done
other:
  br label %done
done:
  %v = phi i32 [ 10, %zero ], [ 20, %one ], [ 30, %two ], [ 40, %other ]
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

; case 0 runs its own block and then the block of case 1; the default goes straight to the merge block:
; id & 3 == 0 writes 3, == 1 writes 2, the others write 0
define void @switch_fallthrough(ptr addrspace(1) noalias nocapture %out, ptr addrspace(1) noalias nocapture readonly %in, i32 %id) local_unnamed_addr #0 {
entry:
  %idx = zext i32 %id to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %idx
  %sel = and i32 %id, 3
  switch i32 %sel, label %done [
    i32 0, label %c0
    i32 1, label %c1
  ]
c0:
  br label %c1
c1:
  %a = phi i32 [ 1, %c0 ], [ 0, %entry ]
  %b = add i32 %a, 2
  br label %done
done:
  %v = phi i32 [ %b, %c1 ], [ 0, %entry ]
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

; cases 1 and 3 share a block and the default is the merge block: in[id] + 1 for odd id & 3, in[id] + 2 for 2, and
; 0 for 0
define void @switch_shared(ptr addrspace(1) noalias nocapture %out, ptr addrspace(1) noalias nocapture readonly %in, i32 %id) local_unnamed_addr #0 {
entry:
  %idx = zext i32 %id to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %idx
  %pin = getelementptr inbounds i32, ptr addrspace(1) %in, i64 %idx
  %x = load i32, ptr addrspace(1) %pin, align 4
  %sel = and i32 %id, 3
  switch i32 %sel, label %done [
    i32 1, label %odd
    i32 3, label %odd
    i32 2, label %two
  ]
odd:
  %a = add i32 %x, 1
  br label %done
two:
  %b = add i32 %x, 2
  br label %done
done:
  %v = phi i32 [ %a, %odd ], [ %b, %two ], [ 0, %entry ]
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

; a switch in one arm of a conditional branch: ids below 8 write 5, 6, 6 or 8 for id & 3, the others write -1
define void @switch_nested(ptr addrspace(1) noalias nocapture %out, ptr addrspace(1) noalias nocapture readonly %in, i32 %id) local_unnamed_addr #0 {
entry:
  %idx = zext i32 %id to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %idx
  %low = icmp ult i32 %id, 8
  br i1 %low, label %inner, label %high
inner:
  %sel = and i32 %id, 3
  switch i32 %sel, label %d [
    i32 0, label %c0
    i32 3, label %c3
  ]
c0:
  br label %join
c3:
  br label %join
d:
  br label %join
join:
  %v = phi i32 [ 5, %c0 ], [ 8, %c3 ], [ 6, %d ]
  br label %done
high:
  br label %done
done:
  %r = phi i32 [ %v, %join ], [ -1, %high ]
  store i32 %r, ptr addrspace(1) %p, align 4
  ret void
}

; a switch in a loop body: the sum over i < 4 of 1, 10, 100 or 1000 for (id + i) & 3, which is 1111
define void @switch_loop(ptr addrspace(1) noalias nocapture %out, ptr addrspace(1) noalias nocapture readonly %in, i32 %id) local_unnamed_addr #0 {
entry:
  %idx = zext i32 %id to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %idx
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %next, %latch ]
  %acc = phi i32 [ 0, %entry ], [ %sum, %latch ]
  %t = add i32 %id, %i
  %sel = and i32 %t, 3
  switch i32 %sel, label %d [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  br label %latch
c1:
  br label %latch
c2:
  br label %latch
d:
  br label %latch
latch:
  %v = phi i32 [ 1, %c0 ], [ 10, %c1 ], [ 100, %c2 ], [ 1000, %d ]
  %sum = add i32 %acc, %v
  %next = add i32 %i, 1
  %more = icmp ult i32 %next, 4
  br i1 %more, label %loop, label %exit
exit:
  store i32 %sum, ptr addrspace(1) %p, align 4
  ret void
}

; every case stores and returns on its own: 10, 20, 30 or 40 (the default) for id & 3
define void @switch_returns(ptr addrspace(1) noalias nocapture %out, ptr addrspace(1) noalias nocapture readonly %in, i32 %id) local_unnamed_addr #0 {
entry:
  %idx = zext i32 %id to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %idx
  %sel = and i32 %id, 3
  switch i32 %sel, label %c3 [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
  ]
c0:
  store i32 10, ptr addrspace(1) %p, align 4
  ret void
c1:
  store i32 20, ptr addrspace(1) %p, align 4
  ret void
c2:
  store i32 30, ptr addrspace(1) %p, align 4
  ret void
c3:
  store i32 40, ptr addrspace(1) %p, align 4
  ret void
}

; all four values of id & 3 have a case and the default is unreachable: 10, 20, 30 or 40
define void @switch_unreachable_default(ptr addrspace(1) noalias nocapture %out, ptr addrspace(1) noalias nocapture readonly %in, i32 %id) local_unnamed_addr #0 {
entry:
  %idx = zext i32 %id to i64
  %p = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %idx
  %sel = and i32 %id, 3
  switch i32 %sel, label %bad [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
    i32 3, label %c3
  ]
c0:
  br label %done
c1:
  br label %done
c2:
  br label %done
c3:
  br label %done
bad:
  unreachable
done:
  %v = phi i32 [ 10, %c0 ], [ 20, %c1 ], [ 30, %c2 ], [ 40, %c3 ]
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

attributes #0 = { nounwind }

!llvm.module.flags = !{!0}
!air.version = !{!1}
!air.language_version = !{!2}
!air.kernel = !{!10, !11, !12, !13, !14, !15, !16}

!0 = !{i32 1, !"wchar_size", i32 4}
!1 = !{i32 2, i32 2, i32 0}
!2 = !{!"Metal", i32 2, i32 2, i32 0}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"int", !"air.arg_name", !"out"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"int", !"air.arg_name", !"in"}
!7 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
!10 = !{ptr @switch_phi, !3, !4}
!11 = !{ptr @switch_fallthrough, !3, !4}
!12 = !{ptr @switch_shared, !3, !4}
!13 = !{ptr @switch_nested, !3, !4}
!14 = !{ptr @switch_loop, !3, !4}
!15 = !{ptr @switch_returns, !3, !4}
!16 = !{ptr @switch_unreachable_default, !3, !4}
