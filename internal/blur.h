// GRINCH menu backdrop: full-screen gaussian blur of the game frame + dark tint.
// Core-profile GL only (MC 1.21 is a core context): VAO/shader/FBO, no fixed function.
#pragma once

namespace grinch::internal::blur {
// (Re)create resources for a window size. Safe to call every frame.
void ensure(int w, int h);
// Capture the backbuffer, blur it (9-tap passes at 1/4 res), draw it back dimmed.
// `dim` 0..1 mixes toward the GRINCH background color (1 = solid), `alpha` 0..1 fades the
// whole thing over the game, `strength` 1..20 is how many H/V pass pairs, each wider.
void drawBackdrop(float dim, float alpha, int strength);
}
