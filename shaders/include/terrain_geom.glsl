#ifndef SATLIGHTSIM_TERRAIN_GEOM_GLSL
#define SATLIGHTSIM_TERRAIN_GEOM_GLSL
// ── Observer-relative geometry, all without forming a 6.4e6-m coordinate ─────────────────────
// q = point - (the observer's sea-level point), in the observer's ENU axes. The march builds it as
// vec3(0, 0, hEye) + t * dir.

// Height above the sea-level sphere. |p|^2 - R^2 = 2 R q.z + |q|^2, divided by |p| + R.
float tdAltitude(vec3 q) {
    float len = length(vec3(q.xy, R_EARTH + q.z));
    return (2.0 * R_EARTH * q.z + dot(q, q)) / (len + R_EARTH);
}

// The point on the sea-level sphere below q, as an offset from the observer's sea-level point
// (ENU axes). R*p/|p| - (0,0,R) with its z formed as -R |q.xy|^2 / ((R+q.z+|p|) |p|): exact.
vec3 tdSphereOffset(vec3 q) {
    float rz  = R_EARTH + q.z;
    float len = length(vec3(q.xy, rz));
    float s   = R_EARTH / len;
    float r2  = dot(q.xy, q.xy);
    return vec3(q.x * s, q.y * s, -R_EARTH * r2 / ((rz + len) * len));
}

// ECEF unit up at q.
vec3 tdUpECEF(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ) {
    return normalize(q.x * enuX + q.y * enuY + (R_EARTH + q.z) * enuZ);
}

vec2 tdUV(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ) {
    return posToUV(q.x * enuX + q.y * enuY + (R_EARTH + q.z) * enuZ);
}
#endif
