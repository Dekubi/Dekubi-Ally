// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Perceptual Spectral Super-Resolution (PSSR) spatial reconstruction shader:
// 1. Estimates local edge orientation & coherence via Sobel gradients in Rec.709 luma.
// 2. Reconstructs sub-pixel samples with an edge-directed anisotropic elliptical Lanczos2 kernel
//    (stretched along the edge tangent, compressed across the edge normal) to eliminate stair-stepping.
// 3. Applies neighborhood min/max anti-ringing clamping so high-contrast UI/text has zero halos.
// 4. Applies contrast-adaptive perceptual sharpening to restore micro-detail without over-sharpening.

#version 460 core

layout (location = 0) in vec2 frag_tex_coord;
layout (location = 0) out vec4 color;
layout (binding = 0) uniform sampler2D color_texture;

float luma(vec3 c) {
    return dot(c, vec3(0.2126f, 0.7152f, 0.0722f));
}

float lanczos2Weight(float d2) {
    // Fast polynomial approximation of Lanczos2 on squared distance d2 in [0, 4]
    float x = clamp(d2 * 0.25f, 0.0f, 1.0f);
    float a = (0.4f * d2 - 1.0f);
    float b = (1.0f - x);
    return a * a * b * b;
}

void main() {
    vec2 tex_size = vec2(textureSize(color_texture, 0));
    vec2 inv_size = 1.0f / tex_size;

    // Texel-space position and sub-pixel offset relative to nearest texel center
    vec2 tc = frag_tex_coord * tex_size - 0.5f;
    vec2 f = fract(tc);
    vec2 base_uv = (floor(tc) + 0.5f) * inv_size;

    // 3x3 neighborhood around the nearest texel for edge analysis & anti-ringing bounds
    vec3 tl = texture(color_texture, base_uv + vec2(-1.0f, -1.0f) * inv_size).rgb;
    vec3 tc0 = texture(color_texture, base_uv + vec2( 0.0f, -1.0f) * inv_size).rgb;
    vec3 tr = texture(color_texture, base_uv + vec2( 1.0f, -1.0f) * inv_size).rgb;
    vec3 ml = texture(color_texture, base_uv + vec2(-1.0f,  0.0f) * inv_size).rgb;
    vec3 mc = texture(color_texture, base_uv).rgb;
    vec3 mr = texture(color_texture, base_uv + vec2( 1.0f,  0.0f) * inv_size).rgb;
    vec3 bl = texture(color_texture, base_uv + vec2(-1.0f,  1.0f) * inv_size).rgb;
    vec3 bc = texture(color_texture, base_uv + vec2( 0.0f,  1.0f) * inv_size).rgb;
    vec3 br = texture(color_texture, base_uv + vec2( 1.0f,  1.0f) * inv_size).rgb;

    float l_tl = luma(tl), l_tc = luma(tc0), l_tr = luma(tr);
    float l_ml = luma(ml), l_mc = luma(mc),  l_mr = luma(mr);
    float l_bl = luma(bl), l_bc = luma(bc),  l_br = luma(br);

    // Sobel gradient -> edge normal & tangent
    float gx = (l_tr + 2.0f * l_mr + l_br) - (l_tl + 2.0f * l_ml + l_bl);
    float gy = (l_bl + 2.0f * l_bc + l_br) - (l_tl + 2.0f * l_tc + l_tr);
    float grad_len = length(vec2(gx, gy));
    vec2 dir = grad_len > 1e-4f ? vec2(gx, gy) / grad_len : vec2(1.0f, 0.0f);
    vec2 tangent = vec2(-dir.y, dir.x);

    // Anisotropy strength scales smoothly with local edge contrast
    float aniso = clamp(grad_len * 2.5f, 0.0f, 1.0f);
    float stretch_n = mix(1.0f, 1.65f, aniso); // tighter across edge normal (sharper edge)
    float stretch_t = mix(1.0f, 0.65f, aniso); // wider along edge tangent (smoother diagonals)

    // 12-tap edge-directed elliptical Lanczos2 reconstruction
    vec3 acc = vec3(0.0f);
    float wsum = 0.0f;

    // Inner 2x2 footprint (always included + provides tight anti-ringing bounds)
    vec3 c00 = mc;
    vec3 c10 = mr;
    vec3 c01 = bc;
    vec3 c11 = br;
    vec3 min4 = min(min(c00, c10), min(c01, c11));
    vec3 max4 = max(max(c00, c10), max(c01, c11));

    const vec2 offsets[12] = vec2[12](
        vec2( 0.0f,  0.0f), vec2( 1.0f,  0.0f), vec2( 0.0f,  1.0f), vec2( 1.0f,  1.0f),
        vec2(-1.0f,  0.0f), vec2( 2.0f,  0.0f), vec2( 0.0f, -1.0f), vec2( 0.0f,  2.0f),
        vec2(-1.0f,  1.0f), vec2( 2.0f,  1.0f), vec2( 1.0f, -1.0f), vec2( 1.0f,  2.0f)
    );

    for (int i = 0; i < 12; ++i) {
        vec2 o = offsets[i];
        vec2 d = o - f;
        float dn = dot(d, dir) * stretch_n;
        float dt = dot(d, tangent) * stretch_t;
        float d2 = dn * dn + dt * dt;
        float w = lanczos2Weight(d2);
        vec3 s = (i == 0) ? mc :
                 (i == 1) ? mr :
                 (i == 2) ? bc :
                 (i == 3) ? br :
                 (i == 4) ? ml :
                 (i == 6) ? tc0 :
                 (i == 8) ? bl :
                 (i == 10) ? tr :
                 texture(color_texture, base_uv + o * inv_size).rgb;
        acc += s * w;
        wsum += w;
    }

    vec3 recon = (wsum > 1e-5f) ? (acc / wsum) : texture(color_texture, frag_tex_coord).rgb;
    // Anti-ringing clamp to local 2x2 convex hull
    recon = clamp(recon, min4, max4);

    // Contrast-adaptive perceptual spectral sharpening (RCAS-inspired, luma-weighted)
    vec3 cross_avg = 0.25f * (tc0 + bc + ml + mr);
    vec3 detail = recon - cross_avg;
    float local_min = min(min(l_tc, l_bc), min(l_ml, l_mr));
    float local_max = max(max(l_tc, l_bc), max(l_ml, l_mr));
    float contrast = clamp(local_max - local_min, 0.0f, 1.0f);
    // Peak sharpening on mid-contrast textures, attenuated on flat areas and hard binary edges
    float sharp_gain = mix(0.22f, 0.06f, smoothstep(0.25f, 0.85f, contrast)) * smoothstep(0.01f, 0.08f, contrast);
    vec3 result = clamp(recon + detail * sharp_gain, 0.0f, 1.0f);

    color = vec4(result, 1.0f);
}
