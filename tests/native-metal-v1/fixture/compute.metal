#include <metal_stdlib>
using namespace metal;

kernel void c_main(device const uint *x [[buffer(0)]],
                   device uint *y [[buffer(1)]],
                   uint i [[thread_position_in_grid]]) {
    y[i] = x[i] * 1664525u + 1013904223u;
}
