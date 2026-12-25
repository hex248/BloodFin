// draws mpv's frames into memory, for windows that have to show them as pictures.
#pragma once
#include "render.h"

typedef struct BfCopied BfCopied;

extern const BfRenderTarget bf_copied_target; // its target is a BfCopied

BfCopied *bf_copied_new(void);
void      bf_copied_free(BfCopied *c);
// see bf_video_frame.
size_t    bf_copied_take(BfCopied *c, const uint8_t **pixels, uint32_t *w, uint32_t *h);
