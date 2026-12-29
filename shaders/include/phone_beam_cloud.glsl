// The one place where clouds dim a mirror's beam on a phone: the share of it that is left under them, at the point p (ENU metres from the
// sea level under the eye) of a beam that comes from the direction s. phone_shafts.vert asks once a beam, sat_sky_phone.frag once a
// pixel in a pool of light. PHONE_BEAM_CLOUDS: with the map of phone_cloud_map.glsl (include it first).
float phoneBeamCloud(vec3 p, vec3 s)
{
#ifdef PHONE_BEAM_CLOUDS
    return phoneCloudAbove(p + s * (2000.0 / max(s.z, 0.2)));   // (where the beam passes 2 km over the ground, not straight above)
#else
    return 1.0;
#endif
}
