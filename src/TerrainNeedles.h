#pragma once
// Needles and pits in a streamed elevation tile (docs/subsystems/terrain.md, "Streamed elevation", "Needles"): takes out
// what is too thin for its height to be ground. h = side x side heights (m), zoom and y = the tile's. The pixels changed.
int terrainDropNeedles(float *h, int side, int zoom, int y);
