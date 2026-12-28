#ifndef NEMU_DEVICE_SCEMU_H
#define NEMU_DEVICE_SCEMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif
    typedef enum { SCEMU_SC88PRO, SCEMU_SD90 } ScemuModel;

    bool nemu_scemu_open(ScemuModel model, uint32_t rate);
    void nemu_scemu_close(ScemuModel model);
    bool nemu_scemu_midi(ScemuModel model, unsigned port, const uint8_t *bytes, size_t count);
    uint32_t nemu_scemu_pending(ScemuModel model);
    bool nemu_scemu_render(ScemuModel model, int16_t *stereo, size_t frames);
#ifdef __cplusplus
}
#endif
#endif
