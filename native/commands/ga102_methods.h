#ifndef NVMTL_GA102_METHODS_H
#define NVMTL_GA102_METHODS_H

#include <stdint.h>
#include "class/clc56f.h"
#include "nvmisc.h"

static inline uint32_t ga102_inc_method(uint32_t subchannel, uint32_t method, uint32_t count)
{
    return DRF_DEF(C56F, _DMA_INCR, _OPCODE, _VALUE) |
           DRF_NUM(C56F, _DMA_INCR, _SUBCHANNEL, subchannel) |
           DRF_NUM(C56F, _DMA_INCR, _COUNT, count) |
           DRF_NUM(C56F, _DMA_INCR, _ADDRESS, method >> 2);
}

static inline uint32_t ga102_immediate_method(uint32_t subchannel, uint32_t method, uint32_t data)
{
    return DRF_NUM(C56F, _DMA_IMMD, _OPCODE, (uint32_t)NVC56F_DMA_IMMD_OPCODE_VALUE) |
           DRF_NUM(C56F, _DMA_IMMD, _SUBCHANNEL, subchannel) |
           DRF_NUM(C56F, _DMA_IMMD, _ADDRESS, method >> 2) |
           DRF_NUM(C56F, _DMA_IMMD, _DATA, data);
}

#endif
