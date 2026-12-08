# License

Sat Light Sim's own source code — the C++, GLSL, CMake and Python written for this project — is released under
the MIT License below.

**Not covered by the MIT License:** third-party libraries, assets, data and shader code that is bundled with or
adapted into this project. Each keeps its own license, listed in [`THIRD_PARTY_NOTICES.txt`](THIRD_PARTY_NOTICES.txt).
In particular:

- The ocean wave functions in `shaders/sat_sky.frag`, adapted from "Seascape" by Alexander Alekseev (TDM, 2014),
  remain under **CC BY-NC-SA 3.0**.
- The city lights detail textures (`city_day_detail.*`, `city_night_detail.*`, from RSSVE) are under
  **CC BY-NC-SA 4.0**.
- The derived star catalogue (`assets/stars/star_catalog.bin`, from the HYG database) is under **CC BY-SA 4.0**.
- Textures, music, sounds and data from other sources are under the terms given in `THIRD_PARTY_NOTICES.txt`.

Because some of that content is NonCommercial, a build of Sat Light Sim as distributed (with those assets and
shaders) may not be sold or used commercially, even though the project's own code may.

---

## MIT License

Copyright (c) 2026 largepizza

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
