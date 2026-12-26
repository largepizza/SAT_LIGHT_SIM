// The picture of the aurora's and the airglow's slow noises (aurora_tab.comp writes it, cloud_march.comp -DAURORA_TAB reads it).
// Rows 0-255: the aurora over azimuth round the magnetic pole x distance from it, 0-45 degrees: r coverage, g edge ripple.
// Rows 256-383: the red airglow over the Earth (in the wind's frame), longitude x latitude: rgb its three noises.
// Rows 384-415: the curtains' shimmer, distance from the pole 0-45 degrees x height 0-700 km: r.
// The last column is the first one again, so the seam needs no wrapping sampler.
const vec2  kAurTabSize = vec2(512.0, 416.0);
const float kAurTabRows = 256.0, kAurTabColat = 0.785398, kAirTabRows = 128.0, kShimTabRows = 32.0, kShimTabAltM = 700000.0;
vec2 auroraTabUv(float az, float colat) {
    return vec2(0.5 + (az / 6.28318531 + 0.5) * (kAurTabSize.x - 1.0), 0.5 + min(colat / kAurTabColat, 1.0) * (kAurTabRows - 1.0)) / kAurTabSize;
}
vec2 shimmerTabUv(float colat, float altM) {
    return vec2(0.5 + min(colat / kAurTabColat, 1.0) * (kAurTabSize.x - 1.0),
                kAurTabRows + kAirTabRows + 0.5 + clamp(altM / kShimTabAltM, 0.0, 1.0) * (kShimTabRows - 1.0)) / kAurTabSize;
}
// The composite in four layers, one marched a frame: layer k holds texel ofs(k) of each 2 x 2, all four side by side in one image.
ivec2 auroraLayerOfs(int k) { return ivec2(k == 1 || k == 2 ? 1 : 0, k == 1 || k == 3 ? 1 : 0); }
ivec2 auroraLayerAt(int k, ivec2 size) { return ivec2(k & 1, k >> 1) * ((size + 1) / 2); }
vec2 airglowTabUv(vec3 d) {
    return vec2(0.5 + (atan(d.y, d.x) / 6.28318531 + 0.5) * (kAurTabSize.x - 1.0),
                kAurTabRows + 0.5 + acos(clamp(d.z, -1.0, 1.0)) / 3.14159265 * (kAirTabRows - 1.0)) / kAurTabSize;
}
