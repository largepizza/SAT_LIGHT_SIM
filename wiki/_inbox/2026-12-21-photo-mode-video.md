---
pages: [new: photo-mode video section on the photo mode page]
code: [src/simulations/SatelliteSimPhotoVideo.cpp, src/simulations/SatelliteSimPhotoVideo.h]
---
## Now
Photo mode exports video. The Video group of the photo mode window (settings.json `photo.video`) takes exposures one after another in
sim time and writes an H.264 MP4 to exports/photo. Three kinds: Trails (exposures of 1 s stacked, lighten or add, one or more per
frame, staying or fading over a trail length), Time-lapse (each frame its own exposure, 10 s every 30 s by default) and Real time
(short exposures at the video's pace x a speed), the last from the sensor or from the app's own view (satellite models, debris,
flashes and dust; monochrome by default). Defaults: trails, 240 frames, 30 fps, 1920x1080. The light meter sets the ISO once, the
display levels come from the first frame and hold. The stack is made of noise-free electrons and one exposure's grain is added
last, so noise does not climb with the number of exposures. Exposures also draw a collision's approaching satellite as a point and
its flash (kinetic energy of the smaller body x 1e-3 as light over ~0.2 s).

## History
Trail videos were stacked by hand from FITS subs (190 subs, 1.7 GB). A one-second sub of the 2040 sky takes about 0.25 s at
1920x1080 against 2.3 s through `sensor cam seq` at 1500x1000 (RTX 3070): the star field, nebulae, city lights and scene are kept from one
exposure to the next, and no truth list is made.
