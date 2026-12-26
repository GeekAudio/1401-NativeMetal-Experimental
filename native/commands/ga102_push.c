#include "ga102_push.h"

#include "class/cla06fsubch.h"
#include "ga102_methods.h"
#include "class/clc7c0.h"

static bool address_range_fits(uint64_t va, uint64_t size, uint32_t high_mask)
{
    const uint64_t last_va = ((uint64_t)high_mask << 32) | UINT32_MAX;
    return va != 0 && size != 0 && va <= last_va && size - 1 <= last_va - va;
}

static bool valid_timeline(uint32_t channel_class, uint64_t va, uint64_t value)
{
    return channel_class == AMPERE_CHANNEL_GPFIFO_A && value != 0 &&
           va % sizeof(uint64_t) == 0 &&
           address_range_fits(va, sizeof(uint64_t), DRF_MASK(NVC56F_SEM_ADDR_HI_OFFSET));
}

static void encode_semaphore(uint32_t *words, uint64_t va, uint64_t value, uint32_t operation)
{
    words[0] = ga102_inc_method(0, NVC56F_SEM_ADDR_LO, 5);
    words[1] = DRF_NUM(C56F, _SEM_ADDR_LO, _OFFSET, (uint32_t)va >> 2);
    words[2] = DRF_NUM(C56F, _SEM_ADDR_HI, _OFFSET, va >> 32);
    words[3] = (uint32_t)value;
    words[4] = (uint32_t)(value >> 32);
    words[5] = operation | DRF_DEF(C56F, _SEM_EXECUTE, _PAYLOAD_SIZE, _64BIT);
}

size_t ga102_push_acquire64(uint32_t *words, size_t capacity_words, uint32_t channel_class,
                            uint64_t timeline_va, uint64_t value)
{
    if (!words || capacity_words < GA102_ACQUIRE64_WORDS ||
        !valid_timeline(channel_class, timeline_va, value))
        return 0;

    encode_semaphore(words, timeline_va, value,
                     DRF_DEF(C56F, _SEM_EXECUTE, _OPERATION, _ACQ_STRICT_GEQ) |
                     DRF_DEF(C56F, _SEM_EXECUTE, _ACQUIRE_SWITCH_TSG, _EN));
    return GA102_ACQUIRE64_WORDS;
}

static void encode_sysmem_operation(uint32_t *words, uint32_t operation)
{
    words[0] = ga102_inc_method(0, NVC56F_MEM_OP_A, 4);
    words[1] = 0;
    words[2] = 0;
    words[3] = DRF_DEF(C56F, _MEM_OP_C, _MEMBAR_TYPE, _SYS_MEMBAR);
    words[4] = DRF_NUM(C56F, _MEM_OP_D, _OPERATION, operation);
}

size_t ga102_push_release_sysmem64(uint32_t *words, size_t capacity_words, uint32_t channel_class,
                                   uint64_t timeline_va, uint64_t value)
{
    if (!words || capacity_words < GA102_RELEASE_SYSMEM64_WORDS ||
        !valid_timeline(channel_class, timeline_va, value))
        return 0;

    words[0] = ga102_immediate_method(0, NVC56F_WFI, NVC56F_WFI_SCOPE_CURRENT_VEID);
    encode_sysmem_operation(words + 1, NVC56F_MEM_OP_D_OPERATION_MEMBAR);
    encode_sysmem_operation(words + 6, NVC56F_MEM_OP_D_OPERATION_L2_SYSMEM_INVALIDATE);
    encode_sysmem_operation(words + 11, NVC56F_MEM_OP_D_OPERATION_MEMBAR);
    encode_semaphore(words + 16, timeline_va, value,
                     DRF_DEF(C56F, _SEM_EXECUTE, _OPERATION, _RELEASE) |
                     DRF_DEF(C56F, _SEM_EXECUTE, _RELEASE_WFI, _EN) |
                     DRF_DEF(C56F, _SEM_EXECUTE, _RELEASE_TIMESTAMP, _DIS));
    words[22] = ga102_inc_method(0, NVC56F_NON_STALL_INTERRUPT, 1);
    words[23] = 0;
    return GA102_RELEASE_SYSMEM64_WORDS;
}

size_t ga102_encode_gpfifo_entry(uint32_t *words, size_t capacity_words, uint32_t channel_class,
                                 uint64_t push_va, uint64_t push_bytes, bool no_prefetch)
{
    const uint64_t length_words = push_bytes / sizeof(uint32_t);
    if (!words || capacity_words < GA102_GPFIFO_ENTRY_WORDS ||
        channel_class != AMPERE_CHANNEL_GPFIFO_A ||
        push_va % sizeof(uint32_t) != 0 || push_bytes % sizeof(uint32_t) != 0 ||
        length_words > DRF_MASK(NVC56F_GP_ENTRY1_LENGTH) ||
        !address_range_fits(push_va, push_bytes, DRF_MASK(NVC56F_GP_ENTRY1_GET_HI)))
        return 0;

    words[0] = DRF_NUM(C56F, _GP_ENTRY0, _GET, (uint32_t)push_va >> 2);
    words[1] = DRF_NUM(C56F, _GP_ENTRY1, _GET_HI, push_va >> 32) |
               DRF_NUM(C56F, _GP_ENTRY1, _LENGTH, length_words) |
               DRF_NUM(C56F, _GP_ENTRY1, _SYNC, no_prefetch ? NVC56F_GP_ENTRY1_SYNC_WAIT
                                                            : NVC56F_GP_ENTRY1_SYNC_PROCEED);
    return GA102_GPFIFO_ENTRY_WORDS;
}

size_t ga102_push_launch_qmd(uint32_t *words, size_t capacity_words, uint32_t channel_class,
                             uint32_t bound_compute_class, uint64_t qmd_va)
{
    const uint64_t shifted_va = qmd_va >> 8;
    if (!words || capacity_words < GA102_LAUNCH_QMD_WORDS ||
        channel_class != AMPERE_CHANNEL_GPFIFO_A || bound_compute_class != AMPERE_COMPUTE_B ||
        qmd_va == 0 || (qmd_va & UINT64_C(0xff)) != 0 ||
        shifted_va > DRF_MASK(NVC7C0_SEND_PCAS_A_QMD_ADDRESS_SHIFTED8))
        return 0;

    words[0] = ga102_inc_method(NVA06F_SUBCHANNEL_COMPUTE, NVC7C0_SEND_PCAS_A, 1);
    words[1] = DRF_NUM(C7C0, _SEND_PCAS_A, _QMD_ADDRESS_SHIFTED8, shifted_va);
    words[2] = ga102_immediate_method(NVA06F_SUBCHANNEL_COMPUTE, NVC7C0_SEND_SIGNALING_PCAS2_B,
                                DRF_DEF(C7C0, _SEND_SIGNALING_PCAS2_B, _PCAS_ACTION, _INVALIDATE_COPY_SCHEDULE));
    return GA102_LAUNCH_QMD_WORDS;
}
