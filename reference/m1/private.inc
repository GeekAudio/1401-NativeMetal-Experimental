#include "nvk_cmd_pool.h"
#include "nvk_descriptor_set.h"
#include "sealed.inc"

static bool
m1_identity(const struct nvk_device *dev)
{
   const struct nv_device_info *i = &nvk_device_physical(dev)->info;
   const uint16_t sizes[6] = {0,8,16,32,64,100};
   return i->device_id == 0x2206 && i->chipset == 0x172 && i->sm == 86 && i->type == NV_DEVICE_TYPE_DIS &&
          i->cls_compute == 0xc7c0 && i->cls_eng3d == 0xc797 &&
          i->max_warps_per_mp == 48 && i->max_smem_per_wg_kB == 100 &&
          i->sm_smem_size_count == 6 && !memcmp(i->sm_smem_sizes_kB, sizes, sizeof sizes) &&
          nvk_min_cbuf_alignment(i) == 64 && nak_qmd_size_B(i) == 256 &&
          dev->shader_heap.overalloc == 2048 &&
          !nvk_mem_arena_is_contiguous(&dev->shader_heap.arena);
}

static const struct nvk_cbuf_map m1_map = {
   .cbuf_count = 2,
   .cbufs = {{.type = NVK_CBUF_TYPE_ROOT_DESC},
             {.type = NVK_CBUF_TYPE_DYNAMIC_UBO, .desc_set = 0, .dynamic_idx = 0}}
};

static bool
m1_shader_ok(const struct nvk_shader *s)
{
   if (s->vk.stage != MESA_SHADER_COMPUTE || s->vk.ops != &nvk_shader_ops ||
       s->code_size != sizeof sealed_code || !s->code_ptr || s->nak ||
       s->data_ptr || s->data_size || s->cubin_smem_size ||
       memcmp(s->code_ptr, sealed_code, sizeof sealed_code) ||
       memcmp(&s->info, &sealed_info, sizeof sealed_info) ||
       memcmp(&s->cbuf_map, &m1_map, sizeof m1_map))
      return false;
   for (unsigned i = 0; i < ARRAY_SIZE(s->cubin_bank_size); ++i)
      if (s->cubin_bank_size[i] || s->cubin_bank_addr[i]) return false;
   return true;
}

PUBLIC VkResult nvk_m1_make(VkDevice, VkShaderEXT *, struct m1_capture *);
PUBLIC int nvk_m1_view(VkDevice, VkShaderEXT, VkCommandBuffer, VkDescriptorSet, struct m1_capture *);

PUBLIC VkResult
nvk_m1_make(VkDevice device, VkShaderEXT *out, struct m1_capture *c)
{
   VK_FROM_HANDLE(nvk_device, dev, device);
   *out = VK_NULL_HANDLE;
   memset(c, 0, sizeof *c);
   if (!m1_identity(dev) || m1_pending || m1_target)
      return VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT;
   struct nvk_shader *s = vk_shader_zalloc(&dev->vk, &nvk_shader_ops,
                                           MESA_SHADER_COMPUTE, NULL, sizeof *s);
   if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
   uint8_t *copy = malloc(sizeof sealed_code);
   if (!copy) {
      nvk_shader_destroy(&dev->vk, &s->vk, NULL);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   memcpy(copy, sealed_code, sizeof sealed_code);
   s->code_ptr = copy;
   s->code_size = sizeof sealed_code;
   memcpy(&s->info, &sealed_info, sizeof sealed_info);
   s->cbuf_map = m1_map;
   VkResult result = VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT;
   if (m1_shader_ok(s) && nvk_shader_get_hdr_size(dev, s) == 0 &&
       nvk_shader_get_shader_alignment(dev) == 128) {
      m1_pending = c;
      m1_target = s;
      result = nvk_shader_upload(dev, s);
      m1_pending = NULL;
      m1_target = NULL;
   }
   if (result != VK_SUCCESS) {
      nvk_shader_destroy(&dev->vk, &s->vk, NULL);
      return result;
   }
   c->program = s->upload_addr;
   c->mode = (dev->shader_heap.arena.map_flags & NVKMD_MEM_MAP_WR) ? 1 : 2;
   c->prefetch = dev->shader_heap.overalloc;
   const struct nvk_mem_arena *arena = &dev->shader_heap.arena;
   for (unsigned i = 0; i < nvk_mem_arena_mem_count(arena); ++i) {
      const struct nvk_arena_mem *m = &arena->mem[i];
      uint64_t offset = c->program - m->addr;
      uint64_t n = nvk_mem_arena_mem_size_B(i);
      if (c->program >= m->addr && offset < n && n <= m->mem->size_B)
         c->available = n - offset;
   }
   *out = nvk_shader_to_handle(s);
   return VK_SUCCESS;
}

PUBLIC int
nvk_m1_view(VkDevice device, VkShaderEXT sh, VkCommandBuffer command, VkDescriptorSet ds,
            struct m1_capture *c)
{
   VK_FROM_HANDLE(nvk_device, dev, device);
   VK_FROM_HANDLE(nvk_shader, s, sh);
   VK_FROM_HANDLE(nvk_cmd_buffer, cmd, command);
   VK_FROM_HANDLE(nvk_descriptor_set, set, ds);
   const struct nvk_descriptor_state *desc = &cmd->state.cs.descriptors;
   const struct nvk_cmd_mem *m = cmd->upload_mem;
   if (!m1_identity(dev) || !m1_shader_ok(s) || s->vk.base.device != &dev->vk ||
       nvk_cmd_buffer_device(cmd) != dev || s->upload_addr != c->program ||
       s->hdr_addr != c->program || s->upload_size != sizeof c->bytes ||
       c->seen != 1 || c->available < sizeof c->bytes + 2048 ||
       memcmp(c->bytes, sealed_code, sizeof c->bytes) ||
       cmd->state.cs.shader != s || cmd->state.cs.gdq_chain_open ||
       !m || !m->map || sizeof(desc->root) != sizeof c->root ||
       cmd->upload_offset != sizeof c->root + sizeof c->qmd || m->size_B < cmd->upload_offset ||
       cmd->state.cs.gdq_qmd_map != (void *)((char *)m->map + sizeof c->root) ||
       desc->sets[0].type != NVK_DESCRIPTOR_SET_TYPE_SET || desc->sets[0].set != set ||
       set->base.device != &dev->vk || set->layout->binding_count != 1 ||
       set->layout->binding[0].type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
       set->layout->binding[0].array_size != 1 || set->layout->binding[0].dynamic_buffer_index ||
       set->layout->vk.dynamic_descriptor_count != 1 || !BITSET_TEST(set->layout->dynamic_ubos, 0) ||
       set->size_B || !set->pool->mem || !set->pool->mem->va)
      return 0;
   struct nvk_buffer_address cb;
   if (!nvk_cmd_buffer_get_cbuf_addr(cmd, desc, s, &s->cbuf_map.cbufs[1], &cb) ||
       cb.size != 64) return 0;
   c->cb1_va = cb.base_addr;
   c->set_va = nvk_descriptor_set_addr(set).base_addr;
   c->root_va = m->addr;
   c->qmd_va = m->addr + sizeof c->root;
   memcpy(c->root, m->map, sizeof c->root);
   memcpy(c->qmd, cmd->state.cs.gdq_qmd_map, sizeof c->qmd);
   if (memcmp(c->root, desc->root, sizeof c->root)) return 0;
   unsigned found = 0;
   util_dynarray_foreach(&cmd->pushes, struct nvk_cmd_push, push) {
      if (!push->range) continue;
      if (!push->map || push->range % 4 || push->range > NVK_CMD_MEM_SIZE ||
          push->incomplete || push->no_prefetch) return 0;
      const uint32_t *dw = push->map;
      for (unsigned j = 0; j < push->range / 4; ++j) {
         if (dw[j] != 0x200120ad) continue;
         if (++found != 1 || j + 3 > push->range / 4) return 0;
         memcpy(c->words, dw + j, sizeof c->words);
         c->push_va = push->addr + j * 4;
      }
   }
   return found == 1;
}
