/* SPDX-License-Identifier: MIT
 * Copyright © 2022 Collabora Ltd. and Red Hat Inc.
 * Copyright 2023 Advanced Micro Devices, Inc.
 * Copyright 2018 Intel Corporation
 * Copyright 2025 Alyssa Rosenzweig
 * Copyright 2026 Valve Corporation
 */
#include "nak.h"
#include "nvk_cmd_buffer.h"

const struct nak_constant_offset_info nak_const_offsets_base = {
   .sample_info_cb = 0,
   .sample_locations_offset = nvk_root_descriptor_offset(draw.sample_locations),
   .sample_masks_offset = nvk_root_descriptor_offset(draw.sample_masks),
   .printf_cb = 0,
   .printf_buffer_offset = nvk_root_descriptor_offset(printf_buffer_addr),
};

const struct nak_constant_offset_info nak_const_offsets_turing_graphics = {
   .sample_info_cb = NVK_HW_ROOT_TABLE_FIRST_CB + nvk_hw_root_table_index(draw.sample_locations),
   .sample_locations_offset = nvk_hw_root_table_offset(draw.sample_locations),
   .sample_masks_offset = nvk_hw_root_table_offset(draw.sample_masks),
   .printf_cb = NVK_HW_ROOT_TABLE_FIRST_CB + nvk_hw_root_table_index(printf_buffer_addr),
   .printf_buffer_offset = nvk_hw_root_table_offset(printf_buffer_addr),
};
