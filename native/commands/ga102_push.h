#ifndef GA102_PUSH_H
#define GA102_PUSH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    GA102_ACQUIRE64_WORDS = 6,
    GA102_RELEASE_SYSMEM64_WORDS = 24,
    GA102_GPFIFO_ENTRY_WORDS = 2,
    GA102_LAUNCH_QMD_WORDS = 3
};

size_t ga102_push_acquire64(uint32_t *words, size_t capacity_words, uint32_t channel_class,
                            uint64_t timeline_va, uint64_t value);
size_t ga102_push_release_sysmem64(uint32_t *words, size_t capacity_words, uint32_t channel_class,
                                   uint64_t timeline_va, uint64_t value);
size_t ga102_encode_gpfifo_entry(uint32_t *words, size_t capacity_words, uint32_t channel_class,
                                 uint64_t push_va, uint64_t push_bytes, bool no_prefetch);
size_t ga102_push_launch_qmd(uint32_t *words, size_t capacity_words, uint32_t channel_class,
                             uint32_t bound_compute_class, uint64_t qmd_va);

#ifdef __cplusplus
}
#endif

#endif
