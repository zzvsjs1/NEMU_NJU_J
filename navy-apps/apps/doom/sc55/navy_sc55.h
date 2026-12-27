#ifndef NAVY_SC55_H
#define NAVY_SC55_H

#ifdef __cplusplus
extern "C"
{
#endif

    /* Return 1 after loading a verified SC-55 v1.21 ROM set, or 0 on failure. */
    int navy_sc55_open(int sample_rate);
    void navy_sc55_close(void);
#ifndef __NAVY__
    /* The host device uses acceptance status to report a full MIDI queue. */
    int navy_sc55_queue_midi(const unsigned char *bytes, int len);
    unsigned int navy_sc55_pending_midi(void);
#endif
    void navy_sc55_midi(const unsigned char *bytes, int len);
    void navy_sc55_render(short *stereo, int frames);

#ifdef __cplusplus
}
#endif
#endif
