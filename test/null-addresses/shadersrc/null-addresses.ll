; Copyright (C) 2026 Lubos Dolezel
;
; Hand-written AIR for:
;
;   kernel void pick(device const uint* a [[buffer(0)]], device uint* out [[buffer(1)]],
;                    constant uint& n [[buffer(2)]], uint id [[thread_position_in_grid]]) {
;       device const uint* p = (id & 1) ? a + id : nullptr;          // a PHI with a null incoming value
;       out[id * 3] = p == nullptr ? 7 : *p;
;       device const uint* q = id < n ? a + id : nullptr;            // a select of null
;       out[id * 3 + 1] = q != nullptr ? *q * 2 : 9;
;       device const uint* last = nullptr;                           // a loop PHI that starts as null
;       for (uint i = 0; i < id; ++i) {
;           last = (a[i] & 1) == 0 ? a + i : last;
;       }
;       out[id * 3 + 2] = last == nullptr ? 1000 : *last;
;   }
;
; Assemble and wrap it as README.md describes.

source_filename = "null-addresses"
target triple = "air64-apple-macosx14.0.0"

define void @pick(ptr addrspace(1) %a, ptr addrspace(1) %out, ptr addrspace(2) %n, i32 %id) {
entry:
  %id64 = zext i32 %id to i64
  %base = mul i64 %id64, 3
  %odd = and i32 %id, 1
  %isodd = icmp ne i32 %odd, 0
  br i1 %isodd, label %take, label %join

take:
  %pa = getelementptr inbounds i32, ptr addrspace(1) %a, i64 %id64
  br label %join

join:
  %p = phi ptr addrspace(1) [ %pa, %take ], [ null, %entry ]
  %pnull = icmp eq ptr addrspace(1) %p, null
  br i1 %pnull, label %first, label %readp

readp:
  %pv = load i32, ptr addrspace(1) %p, align 4
  br label %first

first:
  %r0 = phi i32 [ 7, %join ], [ %pv, %readp ]
  %o0 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %base
  store i32 %r0, ptr addrspace(1) %o0, align 4
  %count = load i32, ptr addrspace(2) %n, align 4
  %below = icmp ult i32 %id, %count
  %qa = getelementptr inbounds i32, ptr addrspace(1) %a, i64 %id64
  %q = select i1 %below, ptr addrspace(1) %qa, ptr addrspace(1) null
  %qset = icmp ne ptr addrspace(1) %q, null
  br i1 %qset, label %readq, label %second

readq:
  %qv = load i32, ptr addrspace(1) %q, align 4
  %qv2 = shl i32 %qv, 1
  br label %second

second:
  %r1 = phi i32 [ 9, %first ], [ %qv2, %readq ]
  %b1 = add i64 %base, 1
  %o1 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %b1
  store i32 %r1, ptr addrspace(1) %o1, align 4
  %any = icmp ne i32 %id, 0
  br i1 %any, label %loop, label %after

loop:
  %i = phi i32 [ 0, %second ], [ %inext, %loop ]
  %last = phi ptr addrspace(1) [ null, %second ], [ %lastnext, %loop ]
  %i64 = zext i32 %i to i64
  %ai = getelementptr inbounds i32, ptr addrspace(1) %a, i64 %i64
  %av = load i32, ptr addrspace(1) %ai, align 4
  %abit = and i32 %av, 1
  %even = icmp eq i32 %abit, 0
  %lastnext = select i1 %even, ptr addrspace(1) %ai, ptr addrspace(1) %last
  %inext = add i32 %i, 1
  %more = icmp ult i32 %inext, %id
  br i1 %more, label %loop, label %after

after:
  %found = phi ptr addrspace(1) [ null, %second ], [ %lastnext, %loop ]
  %fnull = icmp eq ptr addrspace(1) %found, null
  br i1 %fnull, label %third, label %readf

readf:
  %fv = load i32, ptr addrspace(1) %found, align 4
  br label %third

third:
  %r2 = phi i32 [ 1000, %after ], [ %fv, %readf ]
  %b2 = add i64 %base, 2
  %o2 = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %b2
  store i32 %r2, ptr addrspace(1) %o2, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}

!0 = !{i32 2, i32 6, i32 0}
!1 = !{!"Metal", i32 3, i32 1, i32 0}
!2 = !{ptr @pick, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7, !8}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"a"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"n"}
!8 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"id"}
