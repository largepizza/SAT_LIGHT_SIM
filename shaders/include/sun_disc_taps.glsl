// The taps over the Sun's drawn disc for its visible share past the surfaces in front (2026-12-09,
// issue_20261208_232321): sat_sky.frag and mesh_deferred_light.comp (both `sunDiscSeen`) read the same 16 points, so
// the sky and the meshes give one answer. A sunflower spiral on the unit disc (r = sqrt((k + 0.5) / 16), golden
// angle): equal areas, no row or column for an edge to cross all at once, so a disc sliding behind a panel's edge or
// a truss changes the share in 1/16 steps (one tap at the centre switched the lens flare whole: a full-screen blink).
#define SUN_DISC_TAPS 16
const vec2 kSunDiscTap[SUN_DISC_TAPS] = vec2[SUN_DISC_TAPS](
    vec2( 0.1768,  0.0000), vec2(-0.2258,  0.2068), vec2( 0.0346, -0.3938), vec2( 0.2846,  0.3712),
    vec2(-0.5222, -0.0924), vec2( 0.4947, -0.3147), vec2(-0.1655,  0.6155), vec2(-0.3156, -0.6076),
    vec2( 0.6846,  0.2500), vec2(-0.7123,  0.2940), vec2( 0.3434, -0.7337), vec2( 0.2537,  0.8089),
    vec2(-0.7647, -0.4432), vec2( 0.8971, -0.1972), vec2(-0.5475,  0.7788), vec2(-0.1265, -0.9761));
