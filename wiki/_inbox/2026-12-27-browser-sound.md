# Browser version: sound no longer depends on frames

- Pages: the browser version, ambient sound and music.
- A thread mixes the sound 100 ms ahead (a phone 200 ms, more after a gap) and the browser's audio thread plays it. Before, the page's own thread did both, and
  every frame over 43 ms was heard: on a held page 37 % of what was played was old sound again. Now none, over five minutes with frames of 100 - 700 ms.
- Sound files are read whole into memory before they play. Hidden, the page is silent, and goes on where it was when it is looked at again.
- Sources: `docs/subsystems/sound.md` "In a browser", `web/vkwgpu/sound.cpp`, `web/page/sound.js`, `src/WebSound.h`.
