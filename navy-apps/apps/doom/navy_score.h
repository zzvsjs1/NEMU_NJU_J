#ifndef NAVY_DOOM_SCORE_H
#define NAVY_DOOM_SCORE_H

typedef struct NavyScore NavyScore;

/* Decodes a MUS or Standard MIDI File into owned events. The source buffer
 * may be released after this call. Invalid or unsupported input returns NULL. */
NavyScore *navy_score_load(const void *data, int length);
void navy_score_free(NavyScore *score);
void navy_score_rewind(NavyScore *score);

/* Use one sample rate between rewinds. The callbacks receive MIDI channel
 * messages and spans of interleaved stereo frames up to the next event.
 * A short return means the score ended; unwritten frames are untouched. */
int navy_score_render(NavyScore *score, int rate, short *stereo, int frames, void (*midi)(const unsigned char *, int), void (*render)(short *, int));

#endif
