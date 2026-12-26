#include "graphics_push.h"
#include "ga102_methods.h"
#include "class/cla06fsubch.h"
#include "class/clc797.h"

static uint32_t immd(uint32_t method, uint32_t value)
{
    return ga102_immediate_method(NVA06F_SUBCHANNEL_3D, method, value);
}

static uint32_t inc(uint32_t method, uint32_t count)
{
    return ga102_inc_method(NVA06F_SUBCHANNEL_3D, method, count);
}

size_t nvmtl_encode_graphics_stage(uint32_t *words, size_t capacity_words, uint32_t fifo_class,
                                   uint32_t graphics_class, const struct nvmtl_program_location *program,
                                   struct nvmtl_buffer_allocation cbuf1)
{
    if (!words || !program || capacity_words < NVMTL_GRAPHICS_STAGE_WORDS ||
        fifo_class != AMPERE_CHANNEL_GPFIFO_A || graphics_class != AMPERE_B)
        return 0;
    if (program->stage != NVMTL_NATIVE_VERTEX && program->stage != NVMTL_NATIVE_FRAGMENT)
        return 0;
    if (!program->space.id || !program->space.generation || cbuf1.space.id != program->space.id ||
        cbuf1.space.generation != program->space.generation)
        return 0;
    const uint64_t max_va = (UINT64_C(1) << 40) - 1;
    const uint64_t program_va = program->header_gpu_va;
    if (!program_va || program_va % 128 || program->program_gpu_va != program_va ||
        program->image_gpu_va != program_va || program->image_bytes <= 128 || program_va > max_va ||
        program->image_bytes - 1 > max_va - program_va || program->code_gpu_va != program_va + 128 ||
        program->entry_gpu_va != program->code_gpu_va || !program->registers ||
        program->registers > DRF_MASK(NVC797_SET_PIPELINE_REGISTER_COUNT_V))
        return 0;
    const uint32_t bound_bytes = 64;
    if (!cbuf1.gpu_va || cbuf1.gpu_va % bound_bytes || cbuf1.bytes < bound_bytes ||
        cbuf1.gpu_va > max_va - (bound_bytes - 1))
        return 0;
    if (program_va <= cbuf1.gpu_va + bound_bytes - 1 &&
        cbuf1.gpu_va <= program_va + program->image_bytes - 1)
        return 0;

    const uint32_t stage = program->stage == NVMTL_NATIVE_VERTEX ?
                           NVC797_SET_PIPELINE_SHADER_TYPE_VERTEX : NVC797_SET_PIPELINE_SHADER_TYPE_PIXEL;
    const uint32_t group = program->stage == NVMTL_NATIVE_VERTEX ? 0 : 4;
    const uint64_t blocks = (program->image_bytes - 1) / 256 + 1;
    words[0] = immd(NVC797_SET_PIPELINE_SHADER(stage),
                    DRF_DEF(C797, _SET_PIPELINE_SHADER, _ENABLE, _TRUE) |
                    DRF_NUM(C797, _SET_PIPELINE_SHADER, _TYPE, stage));
    words[1] = inc(NVC797_SET_PIPELINE_PROGRAM_ADDRESS_A(stage), 3);
    words[2] = (uint32_t)(program_va >> 32);
    words[3] = (uint32_t)program_va;
    words[4] = blocks < 127 ? (uint32_t)blocks : 127;
    words[5] = inc(NVC797_SET_PIPELINE_REGISTER_COUNT(stage), 2);
    words[6] = program->registers;
    words[7] = group;
    words[8] = inc(NVC797_SET_CONSTANT_BUFFER_SELECTOR_A, 3);
    words[9] = bound_bytes;
    words[10] = (uint32_t)(cbuf1.gpu_va >> 32);
    words[11] = (uint32_t)cbuf1.gpu_va;
    words[12] = immd(NVC797_BIND_GROUP_CONSTANT_BUFFER(group),
                     DRF_DEF(C797, _BIND_GROUP_CONSTANT_BUFFER, _VALID, _TRUE) |
                     DRF_NUM(C797, _BIND_GROUP_CONSTANT_BUFFER, _SHADER_SLOT, 1u));
    words[13] = immd(NVC797_INVALIDATE_SHADER_CACHES_NO_WFI,
                     DRF_DEF(C797, _INVALIDATE_SHADER_CACHES_NO_WFI, _CONSTANT, _TRUE));
    return NVMTL_GRAPHICS_STAGE_WORDS;
}

size_t nvmtl_encode_bound_triangle(uint32_t *words, size_t capacity_words,
                                   uint32_t fifo_class, uint32_t graphics_class)
{
    if (!words || capacity_words < NVMTL_TRIANGLE_DRAW_WORDS ||
        fifo_class != AMPERE_CHANNEL_GPFIFO_A || graphics_class != AMPERE_B)
        return 0;
    words[0] = immd(NVC797_SET_PRIMITIVE_TOPOLOGY, NVC797_SET_PRIMITIVE_TOPOLOGY_V_TRIANGLELIST);
    words[1] = immd(NVC797_SET_GLOBAL_BASE_VERTEX_INDEX, 0);
    words[2] = immd(NVC797_SET_VERTEX_ID_BASE, 0);
    words[3] = immd(NVC797_SET_GLOBAL_BASE_INSTANCE_INDEX, 0);
    words[4] = inc(NVC797_SET_DRAW_CONTROL_A, 2);
    words[5] = DRF_DEF(C797, _SET_DRAW_CONTROL_A, _SPLIT_MODE, _NORMAL_BEGIN_NORMAL_END) |
               DRF_DEF(C797, _SET_DRAW_CONTROL_A, _PRIMITIVE_ID, _FIRST) |
               DRF_DEF(C797, _SET_DRAW_CONTROL_A, _INSTANCE_ID, _FIRST) |
               DRF_DEF(C797, _SET_DRAW_CONTROL_A, _INSTANCE_ITERATE_ENABLE, _TRUE);
    words[6] = 1;
    words[7] = inc(NVC797_DRAW_VERTEX_ARRAY_BEGIN_END_A, 2);
    words[8] = 0;
    words[9] = 3;
    return NVMTL_TRIANGLE_DRAW_WORDS;
}
