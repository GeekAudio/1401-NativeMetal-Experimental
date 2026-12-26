#include <metal_stdlib>
using namespace metal;

fragment float4 f_main(float4 position [[position]],
                       device const uint *y [[buffer(0)]]) {
    uint v = y[uint(position.y) * 8u + uint(position.x)];
    return float4(float(v & 255u), float((v >> 8u) & 255u),
                  float((v >> 16u) & 255u), 255.0f) / 255.0f;
}
