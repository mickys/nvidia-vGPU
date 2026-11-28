// SPDX-License-Identifier: MIT
#version 450
layout(binding = 0) uniform sampler2DMS source_image;
#ifdef VULKAN
layout(push_constant) uniform ResolveCoordinates {
    ivec2 source_delta;
};
#else
uniform ivec2 source_delta;
#endif
layout(location = 0) out vec4 resolved;

// Rasterization must be clipped to the validated destination rectangle.
// Reconstruct bytes before summing so half ties match the CPU reference.
void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy) + source_delta;
    uvec4 sum = uvec4(texelFetch(source_image, p, 0) * 255.0 + 0.5)
              + uvec4(texelFetch(source_image, p, 1) * 255.0 + 0.5)
              + uvec4(texelFetch(source_image, p, 2) * 255.0 + 0.5)
              + uvec4(texelFetch(source_image, p, 3) * 255.0 + 0.5);
    resolved = vec4((sum + 2u) / 4u) / 255.0;
}
