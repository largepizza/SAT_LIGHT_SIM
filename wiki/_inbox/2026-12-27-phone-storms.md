# Phone version: thunderstorms (prototype)

- Pages: the phone version's clouds, weather.
- View > Prototypes > "Thunderstorms (in the clouds)", off by default (`phone.proto_weather`; it switches the clouds on with it). The simulation's own storms are drawn
  as towers with an anvil, rain below and lightning as a glow inside: the 16 largest towers and anvils from where one stands. Cyclones have their shield and eye, no arms.
- The menu's Weather tile is there while they are on: a list of storms near and of the strongest anywhere, each with one Watch button.
- After a jump in time the phone's weather map is made over six frames, and the clouds wait for it.
- Sources: `web/MOBILE.md` "The storms", `shaders/phone_cloud_storm.comp`, `src/simulations/SatelliteSimPhoneStorms.cpp`.
