// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct C { half4 m; float other; };
kernel void f(texture2d<half, access::write> t [[texture(0)]], imageblock<C> b, ushort2 l [[thread_position_in_threadgroup]]) {
    if (all(l == 0)) t.write(b.slice(b.data(l)->m, ushort2(0), ushort2(1, 2)), uint2(3, 5));
}
