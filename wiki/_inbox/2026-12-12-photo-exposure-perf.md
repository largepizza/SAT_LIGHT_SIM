---
pages: ["new: rendering/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoSky.cpp, src/simulations/SatelliteSimPhotoNebula.cpp, src/simulations/SatelliteSimPhotoPsf.cpp, src/simulations/SatelliteSimPhotoSceneHook.cpp, src/simulations/SatelliteSimPhoto.cpp, shaders/sensor_image.frag, shaders/sensor_image.comp, shaders/include/sensor_image_sample.glsl, src/photo/NebulaLayers.cpp, shaders/include/sensor_psf.glsl]
---
## Now
A star that moves on the sensor during a stepped exposure (a fixed tripod, alt-az field rotation, satellite
tracking) is drawn from its whole path over the exposure, not batch by batch. The path is halved at sub-step
boundaries until each piece is straight and uniform to 0.05 px and its transmission (extinction times the rendered
scene's terrain and cloud) is flat enough that the trail's brightness stays within a tenth of a pixel's noise; each
piece is one swept segment. A 30 s star trail on the `landscape` camera is one segment, a 600 s one a handful, where
it used to be one per 7.5 s batch: 1.1 M instead of 4.35 M instances at 30 s, 4.75 M instead of 87 M at 600 s. A star
setting behind a ridge is cut at the sub-step where it meets it (it was cut at a batch's middle, up to 2 px off).
`sensor sky path=0` is the old drawing, for an A/B.

Image layers can be held at a coarser grid ("scaled layers"): nodes s target pixels apart, blended bilinearly by the
GPU add, with the same weights summed on the CPU for the reported electrons. The all-sky H-alpha underlay uses it: its
faces (4.6 arcmin a pixel) are composited at nodes a twelfth of a face pixel apart on fine-scaled frames, or 4 px apart
where the underlay is under 0.2 sigma of a pixel's noise (the `landscape` camera), and the nebula layers are composited
at full resolution only over their own boxes, exactly. `sensor nebula nodes=0` is the full-resolution composite.
The pupil PSF's smooth wing is a scaled layer holding its 4-px cells (and its far remainder's 16-px cells), so no
target-sized image is built and uploaded per exposure; `psf.wing.non_finite_cells` counts cells that are not finite.

A nebula layer whose whole rectangle lies behind the view is no longer rendered. A wide frame's list takes layers
well past its edge, and until now any layer with a corner behind the camera was rendered over the whole frame to
put nothing in: on the 147-degree `landscape` camera that was most of every nebula composite, and a 600 s fixed
exposure makes about 20 of them.

A swept trail's stamps (the PSF placed along a segment) sit closer together when the PSF is smaller than a pixel:
at most 1.25 sigma and at least 0.25 px, with the step along the trail's major axis a whole fraction of a pixel. A
long trail of such a PSF used to ripple by a few per cent along its length; drawn as one long segment instead of
hundreds of sub-step pieces, that ripple had become visible against the old drawing.

A deep-sky object on a moving field is judged against the noise of the pixels its TRAIL covers (its disc swept over
the exposure), so faint galaxies a fixed mount smears are skipped as no filter would find them.

## History
- 2026-12-12: whole-path drawing, scaled layers (underlay nodes, smooth-wing cells), trailed rule for objects,
  layers behind the view skipped, finer trail stamps for undersampled PSFs
  (branch photo/perf). Before: one segment per batch per moving star; the underlay and the wing upsampled on the CPU
  to every target pixel.
