#ifndef SATLIGHTSIM_CLOUDS_V2_GLSL
#define SATLIGHTSIM_CLOUDS_V2_GLSL

// Umbrella header for Clouds v2 — split into modular micro-headers (Phase 2):
//   clouds_v2_params.glsl    — UBO + types + wind_field.glsl   (define CV2_PARAMS_ONLY to stop here)
//   clouds_v2_samplers.glsl  — texture bindings + weather/flow (define CV2_WEATHER_ONLY for UBO+weatherTex only,
//                                                               or CV2_SAMPLERS_ONLY to stop after samplers)
//   clouds_v2_low.glsl       — low convective/stratiform + far (define CV2_LOW_ONLY to stop here)
//   clouds_v2_layers.glsl    — mid/high/Cb/anvil/fog/cv2Field  (define CV2_NO_STORM_FIELD to skip Cb/storm/fog)

#include "clouds_v2_params.glsl"

#ifdef CV2_WEATHER_ONLY
layout(set = 0, binding = CV2_WEATHER_BINDING) uniform samplerCube cv2WeatherTex;
#ifndef CV2_WX_LOD
#define CV2_WX_LOD(l) ((l) + 1.0)
#endif
#elif !defined(CV2_PARAMS_ONLY)
#include "clouds_v2_samplers.glsl"
#ifndef CV2_SAMPLERS_ONLY
#include "clouds_v2_low.glsl"
#ifndef CV2_LOW_ONLY
#include "clouds_v2_layers.glsl"
#endif
#endif
#endif

#endif // SATLIGHTSIM_CLOUDS_V2_GLSL
