# Rain, snow and thunder at the eye on a phone

- Pages: the browser version / phones, precipitation, ambient sound.
- With the clouds' prototype on, one probe point finds the rain rate at the eye from the storms and the cloud map the phone draws. Streaks (or flakes), the rain and
  gust sounds follow it; a flash within 45 km thunders with the desktop's delay by distance. The desktop is unchanged.
- Sources: `web/MOBILE.md` "The rain", `shaders/include/phone_rain.glsl`, `phone_rain_probe.comp`, `phone_rain.vert/.frag`, `SatelliteSimPhoneRain.cpp`.
- The rain is seen from outside too: a grey curtain of streaks from the cloud's foot to the ground, under storms and under raining clouds, with the desktop's
  depth. Under a storm the clouds' foot, the ground and the sea are dark. Sources: `phone_cloud_storm.comp`, `phone_cloud_march.comp`, `include/phone_storms.glsl` (`pstUnder`).
