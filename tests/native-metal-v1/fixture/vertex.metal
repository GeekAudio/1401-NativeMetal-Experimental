#include <metal_stdlib>
using namespace metal;

vertex float4 v_main(device const float2 *vertices [[buffer(0)]],
                     uint i [[vertex_id]]) {
    return float4(vertices[i], 0.0f, 1.0f);
}
