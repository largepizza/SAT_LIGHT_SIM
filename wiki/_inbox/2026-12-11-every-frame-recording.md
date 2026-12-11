---
pages: [using/features.md, using/controls.md, development/controls-and-settings.md]
code: [src/simulations/SatelliteSimVideo.cpp, src/simulations/SatelliteSimHarness.cpp, src/VideoRecorder.h]
---
## Now
F5 ("Record Every Frame", rebindable, `KB_VIDEO_FORCED`) starts and stops an every-frame video recording, beside
F6's live recording. Every frame the app draws becomes exactly one video frame and the frame's time step is
1 / the video frame rate whatever the frame took, so a view drawn at 30 fps records as a steady 60-fps video with
the sim's own motion (clouds, seeing, satellites) in it and no repeated frames. While it runs the app is in slow
motion (the badge reads "REC 0:12 every frame, 0.52x speed F5 to stop"), mouse look is scaled by the same factor
so a pan plays back at the speed of the hand, the frame rate is paced at the video's, automatic render scale holds
its ceiling, and the file has no sound. It shares F6's settings (Settings > Display > VIDEO: `display.video_fps`
30 / 60, `video_scale`, `video_ui`) and writes to `<user data>/videos/`. Harness: `video start <name> forced=on`.

## History
Before 2026-12-11 the only steady-rate route for a slow view was a cinematic export (a scripted path); F6 at
~41 frames/s drawn wrote 120 video frames from 91 captures (29 repeats), the every-frame recording 167 from 167.
