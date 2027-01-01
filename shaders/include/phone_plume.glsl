// A piece of a launch's trail (SatelliteSim::PhonePlumes::Piece) and the pass's constants.
struct PlumePiece {
    vec4 p0, p1;   // its ends from the eye (ENU, m; stretched by flat.w along flat.xyz), w the radius there (1 sigma, m)
    vec4 c0, c1;   // the sunlight it scatters toward the eye a unit of optical depth; w x the multiple scattering's share
    vec4 i0, i1;   // the light from all round; w the share of the light behind that is still there however thick it is
    vec4 k;        // cross-section a metre at the ends (a puff: all of it, in x), the ends' place along the trail (m; a puff: a seed)
    vec4 b;        // a direction across it; w < 0 a puff
    vec4 h;        // the ends' billows; the light left on the side away from the Sun; how crisp its edge is
    vec4 flat_;    // its up, and how many times wider than high it is
    vec4 q0, q1;   // on the picture (tangents): q0 = the ends' x y x, the half-width at the first (< 0: all of the picture); q1 = y, the other's
};
layout(std430, set = 0, binding = 0) readonly buffer Pieces { PlumePiece pieces[]; };
layout(push_constant) uniform PC {
    vec4 right, up, fwd;   // the camera's axes (ENU); w: the tangents of half the view across and up
    vec4 sun;
    vec4 size;             // this picture's texels in use, the scene depth's texels to one of them
} pc;
