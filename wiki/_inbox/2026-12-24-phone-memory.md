# Browser build: phones start with less memory; notes of a failed start

- Pages touched: the browser build's page (requirements, limits, publishing).
- A phone is recognised before the program starts (coarse pointer; `?phone=0|1`). It then gets maps one mip level smaller, 192 MB of
  program memory at the start instead of 768, no early compiles of the clouds. On a desktop's real card, Planetarium with streamed
  terrain at 1080x2126: textures, buffers, program and files 2.0 GB at the first view against 4.1 - 4.9 GB. On a phone itself: unmeasured.
- Without BC textures (iPhones, some Android phones) the maps come in ASTC 4x4, streamed pictures of the ground included.
- A start that dies leaves notes in the browser: the next visit shows the step, with Copy, Start and Safe start (Potato).
- The pack is 487 MB in 744 files (itch.io: 500 MB, 1,000).
- Source: web/MOBILE.md "Memory", "When a start fails".
