#pragma once
// AMD FidelityFX Super Resolution 1 (EASU + RCAS), OpenGL 3.3 shaders.
//
// Algorithm adapted from GPUOpen-Effects/FidelityFX-FSR ffx_fsr1.h,
// version 1.20210629. The texel-gather form is expressed with texelFetch so
// the original OpenGL 3.3 renderer requirement remains sufficient.
//
// Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

inline const char *FSR1_EASU_FS = R"(#version 330 core
uniform sampler2D uTex;
uniform vec4 uCon0;   // src/dst xy, 0.5*src/dst-0.5 zw
uniform ivec2 uInputSize;
out vec4 fragColor;

float rcp(float x) { return x != 0.0 ? 1.0 / x : 1e20; }

vec3 tapLoad(ivec2 p) {
	return texelFetch(uTex, clamp(p, ivec2(0), uInputSize - 1), 0).rgb;
}

void easuSet(inout vec2 dir, inout float len, vec2 pp,
             bool biS, bool biT, bool biU, bool biV,
             float lA, float lB, float lC, float lD, float lE) {
	float w = 0.0;
	if (biS) w = (1.0 - pp.x) * (1.0 - pp.y);
	if (biT) w = pp.x * (1.0 - pp.y);
	if (biU) w = (1.0 - pp.x) * pp.y;
	if (biV) w = pp.x * pp.y;
	float dc = lD - lC, cb = lC - lB;
	float lenX = rcp(max(abs(dc), abs(cb)));
	float dirX = lD - lB;
	dir.x += dirX * w;
	lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
	len += lenX * lenX * w;
	float ec = lE - lC, ca = lC - lA;
	float lenY = rcp(max(abs(ec), abs(ca)));
	float dirY = lE - lA;
	dir.y += dirY * w;
	lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
	len += lenY * lenY * w;
}

void easuTap(inout vec3 aC, inout float aW, vec2 off, vec2 dir,
             vec2 len, float lob, float clp, vec3 c) {
	vec2 v = vec2(off.x * dir.x + off.y * dir.y,
	              off.x * -dir.y + off.y * dir.x) * len;
	float d2 = min(v.x * v.x + v.y * v.y, clp);
	float wB = (2.0 / 5.0) * d2 - 1.0;
	float wA = lob * d2 - 1.0;
	wB *= wB;
	wA *= wA;
	wB = (25.0 / 16.0) * wB - (25.0 / 16.0 - 1.0);
	float w = wB * wA;
	aC += c * w;
	aW += w;
}

void main() {
	ivec2 ip = ivec2(gl_FragCoord.xy);
	vec2 pp = vec2(ip) * uCon0.xy + uCon0.zw;
	vec2 fp = floor(pp);
	pp -= fp;
	ivec2 f = ivec2(fp);

	vec3 b = tapLoad(f + ivec2(0, -1));
	vec3 c = tapLoad(f + ivec2(1, -1));
	vec3 e = tapLoad(f + ivec2(-1, 0));
	vec3 ff = tapLoad(f);
	vec3 g = tapLoad(f + ivec2(1, 0));
	vec3 h = tapLoad(f + ivec2(2, 0));
	vec3 i = tapLoad(f + ivec2(-1, 1));
	vec3 j = tapLoad(f + ivec2(0, 1));
	vec3 k = tapLoad(f + ivec2(1, 1));
	vec3 l = tapLoad(f + ivec2(2, 1));
	vec3 n = tapLoad(f + ivec2(0, 2));
	vec3 o = tapLoad(f + ivec2(1, 2));

	float bL = b.b * 0.5 + b.r * 0.5 + b.g;
	float cL = c.b * 0.5 + c.r * 0.5 + c.g;
	float eL = e.b * 0.5 + e.r * 0.5 + e.g;
	float fL = ff.b * 0.5 + ff.r * 0.5 + ff.g;
	float gL = g.b * 0.5 + g.r * 0.5 + g.g;
	float hL = h.b * 0.5 + h.r * 0.5 + h.g;
	float iL = i.b * 0.5 + i.r * 0.5 + i.g;
	float jL = j.b * 0.5 + j.r * 0.5 + j.g;
	float kL = k.b * 0.5 + k.r * 0.5 + k.g;
	float lL = l.b * 0.5 + l.r * 0.5 + l.g;
	float nL = n.b * 0.5 + n.r * 0.5 + n.g;
	float oL = o.b * 0.5 + o.r * 0.5 + o.g;

	vec2 dir = vec2(0.0);
	float len = 0.0;
	easuSet(dir, len, pp, true, false, false, false, bL, eL, fL, gL, jL);
	easuSet(dir, len, pp, false, true, false, false, cL, fL, gL, hL, kL);
	easuSet(dir, len, pp, false, false, true, false, fL, iL, jL, kL, nL);
	easuSet(dir, len, pp, false, false, false, true, gL, jL, kL, lL, oL);

	vec2 dir2 = dir * dir;
	float dirR = dir2.x + dir2.y;
	bool zro = dirR < (1.0 / 32768.0);
	dirR = inversesqrt(dirR);
	dirR = zro ? 1.0 : dirR;
	dir.x = zro ? 1.0 : dir.x;
	dir *= dirR;
	len *= 0.5;
	len *= len;
	float stretch = (dir.x * dir.x + dir.y * dir.y) * rcp(max(abs(dir.x), abs(dir.y)));
	vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
	float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
	float clp = 1.0 / lob;

	vec3 min4 = min(min(ff, g), min(j, k));
	vec3 max4 = max(max(ff, g), max(j, k));
	vec3 aC = vec3(0.0);
	float aW = 0.0;
	easuTap(aC, aW, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, b);
	easuTap(aC, aW, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, c);
	easuTap(aC, aW, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, i);
	easuTap(aC, aW, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, j);
	easuTap(aC, aW, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, ff);
	easuTap(aC, aW, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, e);
	easuTap(aC, aW, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, k);
	easuTap(aC, aW, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, l);
	easuTap(aC, aW, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, h);
	easuTap(aC, aW, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, g);
	easuTap(aC, aW, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, o);
	easuTap(aC, aW, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, n);
	fragColor = vec4(min(max4, max(min4, aC * rcp(aW))), 1.0);
}
)";

inline const char *FSR1_RCAS_FS = R"(#version 330 core
uniform sampler2D uTex;
uniform float uSharpness;
uniform ivec2 uOutputSize;
uniform ivec2 uOrigin;
out vec4 fragColor;
const float RCAS_LIMIT = 0.25 - 1.0 / 16.0;
float rcp(float x) { return x != 0.0 ? 1.0 / x : 1e20; }

vec3 rcasLoad(ivec2 p) {
	p.y = uOutputSize.y - 1 - p.y;   // presentation flips the PSP's row order
	return texelFetch(uTex, clamp(p, ivec2(0), uOutputSize - 1), 0).rgb;
}

void main() {
	ivec2 sp = ivec2(gl_FragCoord.xy) - uOrigin;
	vec3 b = rcasLoad(sp + ivec2(0, -1));
	vec3 d = rcasLoad(sp + ivec2(-1, 0));
	vec3 e = rcasLoad(sp);
	vec3 f = rcasLoad(sp + ivec2(1, 0));
	vec3 h = rcasLoad(sp + ivec2(0, 1));
	float bL = b.b * 0.5 + b.r * 0.5 + b.g;
	float dL = d.b * 0.5 + d.r * 0.5 + d.g;
	float eL = e.b * 0.5 + e.r * 0.5 + e.g;
	float fL = f.b * 0.5 + f.r * 0.5 + f.g;
	float hL = h.b * 0.5 + h.r * 0.5 + h.g;
	float nz = 0.25 * bL + 0.25 * dL + 0.25 * fL + 0.25 * hL - eL;
	float range = max(max(bL, dL), max(eL, max(fL, hL))) - min(min(bL, dL), min(eL, min(fL, hL)));
	nz = clamp(abs(nz) * rcp(range), 0.0, 1.0);
	nz = -0.5 * nz + 1.0;

	vec3 mn4 = min(min(b, d), min(f, h));
	vec3 mx4 = max(max(b, d), max(f, h));
	vec3 hitMin = min(mn4, e) * vec3(rcp(4.0 * mx4.r), rcp(4.0 * mx4.g), rcp(4.0 * mx4.b));
	vec3 hitMax = (1.0 - max(mx4, e)) * vec3(rcp(4.0 * mn4.r - 4.0), rcp(4.0 * mn4.g - 4.0), rcp(4.0 * mn4.b - 4.0));
	vec3 lobe3 = max(-hitMin, hitMax);
	float lobe = max(-RCAS_LIMIT, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * uSharpness;
	lobe *= nz;   // FSR_RCAS_DENOISE
	float rcpL = 1.0 / (4.0 * lobe + 1.0);
	vec3 pix = (lobe * b + lobe * d + lobe * h + lobe * f + e) * rcpL;
	fragColor = vec4(pix, 1.0);
}
)";
