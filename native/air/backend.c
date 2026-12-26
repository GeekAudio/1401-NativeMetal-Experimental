#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "nouveau/compiler/nak.h"
#include "nouveau/headers/nv_device_info.h"
#include "clc797.h"
#include "clc7c0.h"

#ifdef NDEBUG
#error native-air-backend requires the NIR validator
#endif

enum { MAX_VALUES = 4096, MAX_BINDINGS = 31, ROOT_CBUF = 1 };
enum opcode {
   BUFFER, GRID_X, VERTEX_ID, FRAGCOORD, IMM32, ZEXT, GEP, LOAD, STORE,
   MUL, ADD, AND, SHL, LSHR, FDIV, F2U, U2F, POSITION_OUT, COLOR_OUT, END
};

static const struct {
   const char *name;
   unsigned operands;
} instructions[] = {
   [BUFFER] = {"buffer", 2}, [GRID_X] = {"grid_x", 1},
   [VERTEX_ID] = {"vertex_id", 1}, [FRAGCOORD] = {"fragcoord", 2},
   [IMM32] = {"imm32", 2}, [ZEXT] = {"zext", 2}, [GEP] = {"gep", 4},
   [LOAD] = {"load", 4}, [STORE] = {"store", 3},
   [MUL] = {"mul", 3}, [ADD] = {"add", 3}, [AND] = {"and", 3},
   [SHL] = {"shl", 3}, [LSHR] = {"lshr", 3}, [FDIV] = {"fdiv", 3},
   [F2U] = {"f2u", 2}, [U2F] = {"u2f", 2},
   [POSITION_OUT] = {"position_out", 4}, [COLOR_OUT] = {"color_out", 5},
   [END] = {"end", 0}
};

struct program {
   nir_builder b;
   nir_def *values[MAX_VALUES];
   bool addresses[MAX_VALUES];
   unsigned next_id;
   bool bound[MAX_BINDINGS];
   bool input_seen;
   bool output_seen;
   unsigned line;
};

static void
fail(unsigned line, const char *message)
{
   fprintf(stderr, "native-air-backend: line %u: %s\n", line, message);
   exit(EXIT_FAILURE);
}

static uint32_t
number(const char *s, unsigned line)
{
   if (!s || !*s) fail(line, "missing integer operand");
   uint32_t n = 0;
   for (; *s; s++) {
      if (*s < '0' || *s > '9') fail(line, "invalid unsigned decimal");
      unsigned d = *s - '0';
      if (n > (UINT32_MAX - d) / 10) fail(line, "32-bit operand overflow");
      n = n * 10 + d;
   }
   return n;
}

static nir_def *
value(const struct program *p, unsigned id, unsigned bits, bool address)
{
   if (!id || id >= p->next_id || p->values[id]->bit_size != bits ||
       p->addresses[id] != address)
      fail(p->line, "undefined or incorrectly typed SSA operand");
   return p->values[id];
}

static void
require_stage(const struct program *p, mesa_shader_stage stage)
{
   if (p->b.shader->info.stage != stage)
      fail(p->line, "invalid stage for instruction");
}

static unsigned
alignment(const struct program *p, unsigned n)
{
   if (!n || (n & (n - 1)) || n > 128)
      fail(p->line, "invalid memory alignment");
   return n;
}

static void
lower(struct program *p, enum opcode op, const uint32_t *args)
{
   nir_builder *b = &p->b;
   unsigned x = args[1], y = args[2];
   nir_def *result = NULL;
   bool address = false;
   switch (op) {
   case BUFFER:
      if (x >= MAX_BINDINGS) fail(p->line, "invalid Metal buffer slot");
      p->bound[x] = true;
      result = nir_ldc_nv(b, 1, 64, nir_imm_int(b, ROOT_CBUF),
                          nir_imm_int(b, x * 8), .align_mul = 8);
      address = true;
      break;
   case GRID_X: {
      require_stage(p, MESA_SHADER_COMPUTE);
      nir_def *group = nir_channel(b, nir_load_workgroup_id(b), 0);
      nir_def *local = nir_channel(b, nir_load_local_invocation_id(b), 0);
      result = nir_iadd(b, nir_imul_imm(b, group, b->shader->info.workgroup_size[0]), local);
      p->input_seen = true;
      break;
   }
   case VERTEX_ID:
      require_stage(p, MESA_SHADER_VERTEX);
      result = nir_load_vertex_id(b);
      p->input_seen = true;
      break;
   case FRAGCOORD:
      require_stage(p, MESA_SHADER_FRAGMENT);
      if (x > 3) fail(p->line, "invalid position channel");
      result = nir_channel(b, nir_load_frag_coord(b), x);
      p->input_seen = true;
      break;
   case IMM32: result = nir_imm_int(b, x); break;
   case ZEXT: result = nir_u2u64(b, value(p, x, 32, false)); break;
   case GEP:
      if (!args[3]) fail(p->line, "zero byte stride");
      result = nir_iadd(b, value(p, x, 64, true),
                        nir_imul_imm(b, value(p, y, 64, false), args[3]));
      address = true;
      break;
   case LOAD:
      result = nir_load_global(b, 1, 32, nir_iadd_imm(b, value(p, x, 64, true), y),
                               .align_mul = alignment(p, args[3]));
      break;
   case STORE:
      require_stage(p, MESA_SHADER_COMPUTE);
      nir_store_global(b, value(p, x, 32, false), value(p, args[0], 64, true),
                       .align_mul = alignment(p, y));
      p->output_seen = true;
      return;
   case F2U: result = nir_f2u32(b, value(p, x, 32, false)); break;
   case U2F: result = nir_u2f32(b, value(p, x, 32, false)); break;
   case MUL: case ADD: case AND: case SHL: case LSHR: case FDIV: {
      nir_def *a = value(p, x, 32, false), *c = value(p, y, 32, false);
      static const nir_op ops[] = {
         [MUL] = nir_op_imul, [ADD] = nir_op_iadd, [AND] = nir_op_iand,
         [SHL] = nir_op_ishl, [LSHR] = nir_op_ushr, [FDIV] = nir_op_fdiv
      };
      result = nir_build_alu2(b, ops[op], a, c);
      break;
   }
   case POSITION_OUT: case COLOR_OUT: {
      unsigned first = op == COLOR_OUT;
      require_stage(p, first ? MESA_SHADER_FRAGMENT : MESA_SHADER_VERTEX);
      if (p->output_seen || (first && args[0] != 0))
         fail(p->line, "unsupported render output");
      nir_def *rgba[4];
      for (unsigned c = 0; c < 4; ++c) rgba[c] = value(p, args[first+c], 32, false);
      nir_io_semantics sem = {.location = first ? FRAG_RESULT_DATA0 : VARYING_SLOT_POS,
                              .num_slots = 1};
      nir_store_output(b, nir_vec(b, rgba, 4), nir_imm_int(b, 0),
                       .io_semantics = sem, .src_type = nir_type_float32, .write_mask = 15);
      p->output_seen = true;
      return;
   }
   case END:
      return;
   }
   if (!result || args[0] != p->next_id || p->next_id >= MAX_VALUES)
      fail(p->line, "invalid SSA destination");
   p->values[p->next_id] = result;
   p->addresses[p->next_id++] = address;
}

static const char *const stage_names[] = {
   [MESA_SHADER_VERTEX] = "vertex", [MESA_SHADER_FRAGMENT] = "fragment",
   [MESA_SHADER_COMPUTE] = "compute"
};

static void
parse(FILE *stream, struct program *p, const struct nak_compiler *nak,
      const unsigned *local_size)
{
   char line[512];
   bool ended = false;
   while (fgets(line, sizeof(line), stream)) {
      p->line++;
      if (!strchr(line, '\n') && !feof(stream))
         fail(p->line, "oversized or binary IR line");
      char *save = NULL, *cmd = strtok_r(line, " \t\r\n", &save);
      if (!cmd || ended) fail(p->line, "unexpected IR line");
      if (p->line == 1) {
         char *name = strtok_r(NULL, " \t\r\n", &save);
         if (strcmp(cmd, "stage") || !name || strtok_r(NULL, " \t\r\n", &save))
            fail(1, "expected stage header");
         unsigned stage = 0;
         while (stage < ARRAY_SIZE(stage_names) &&
                (!stage_names[stage] || strcmp(stage_names[stage], name))) ++stage;
         if (stage >= ARRAY_SIZE(stage_names)) fail(1, "unknown shader stage");
         p->b = nir_builder_init_simple_shader(stage, nak_nir_options(nak), "air-%s", name);
         p->b.fp_math_ctrl = nir_fp_no_fast_math;
         p->b.shader->info.internal = false;
         if ((stage == MESA_SHADER_COMPUTE) != (local_size != NULL))
            fail(1, "compute requires --local-size X Y Z; graphics forbids it");
         if (local_size)
            for (unsigned i = 0; i < 3; ++i) p->b.shader->info.workgroup_size[i] = local_size[i];
         if (stage == MESA_SHADER_FRAGMENT) p->b.shader->info.fs.origin_upper_left = true;
         p->next_id = 1;
         continue;
      }
      unsigned op = 0;
      while (op < ARRAY_SIZE(instructions) && strcmp(cmd, instructions[op].name)) ++op;
      if (op == ARRAY_SIZE(instructions)) fail(p->line, "unknown IR instruction");
      uint32_t args[5] = {0};
      for (unsigned i = 0; i < instructions[op].operands; i++)
         args[i] = number(strtok_r(NULL, " \t\r\n", &save), p->line);
      if (strtok_r(NULL, " \t\r\n", &save)) fail(p->line, "extra operand");
      lower(p, op, args);
      ended = op == END;
   }
   if (ferror(stream) || !ended || !p->output_seen)
      fail(p->line, "missing end, stage output, or input read failure");
}

static FILE *
output(const char *name)
{
   FILE *f = fopen(name, "wbx");
   if (!f) { perror(name); exit(EXIT_FAILURE); }
   return f;
}

static void
finish(FILE *f)
{
   if (ferror(f) || fclose(f)) fail(0, "artifact write failed");
}

static void
blob(const char *name, const void *data, size_t bytes)
{
   FILE *f = output(name);
   if (fwrite(data, 1, bytes, f) != bytes) fail(0, "short artifact write");
   finish(f);
}

static void
metadata(const struct program *p, const struct nv_device_info *dev, const struct nak_shader_info *s)
{
   bool cs = s->stage == MESA_SHADER_COMPUTE, vs = s->stage == MESA_SHADER_VERTEX;
   FILE *f = output("backend.json");
   fprintf(f, "{\"stage\":\"%s\",\"sm\":%u,\"nir_validated\":true,"
           "\"registers\":%u,\"barriers\":%u,\"shared_bytes\":%u,\"local_bytes\":%u,"
           "\"scratch_bytes\":%u,\"entry_offset\":0,\"code_alignment\":128,\"relocations\":[],",
           stage_names[s->stage], s->sm, s->num_gprs, s->num_control_barriers,
           cs ? s->cs.smem_size : 0, s->slm_size, s->slm_size);
   const char *input = cs ? "thread_position_in_grid.x" : vs ? "vertex_id" : "position";
   bool fs_position = !cs && !vs && p->input_seen;
   fprintf(f, "\"io\":{\"builtins\":[%s%s%s],\"outputs\":[\"%s\"],\"interpolation\":[%s]",
           p->input_seen ? "\"" : "", p->input_seen ? input : "", p->input_seen ? "\"" : "",
           cs ? "buffer_store" : vs ? "position" : "color(0)",
           fs_position ? "{\"input\":\"position\",\"mode\":\"no_perspective\",\"location\":\"center\"}" : "");
   if (fs_position)
      fprintf(f, ",\"origin_upper_left\":%s", p->b.shader->info.fs.origin_upper_left ? "true" : "false");
   fputs("},", f);
   fprintf(f, "\"nak_info\":{\"layout\":\"r13-nak_shader_info\",\"compute_class\":%u,"
           "\"eng3d_class\":%u,\"num_instrs\":%u,\"num_static_cycles\":%" PRIu64 ","
           "\"max_warps_per_sm\":%u,\"crs_size\":%u,\"slm_size\":%u,"
           "\"num_spills_to_mem\":%u,\"num_fills_from_mem\":%u,"
           "\"num_spills_to_reg\":%u,\"num_fills_from_reg\":%u",
           dev->cls_compute, dev->cls_eng3d, s->num_instrs, s->num_static_cycles,
           s->max_warps_per_sm, s->crs_size, s->slm_size, s->num_spills_to_mem,
           s->num_fills_from_mem, s->num_spills_to_reg, s->num_fills_from_reg);
   if (cs)
      fprintf(f, ",\"local_size\":[%u,%u,%u],\"qmd_bytes\":%u,\"qmd_alignment\":%u",
              s->cs.local_size[0], s->cs.local_size[1], s->cs.local_size[2],
              nak_qmd_size_B(dev), NAK_QMD_ALIGN_B);
   else {
      fprintf(f, ",\"header_file\":\"header.bin\",\"header_dwords\":%zu,"
              "\"upload_header_offset\":0,\"upload_code_offset\":%zu",
              ARRAY_SIZE(s->hdr), sizeof(s->hdr));
      if (!vs)
         fprintf(f, ",\"writes_depth\":%u,\"reads_sample_mask\":%u,\"uses_sample_shading\":%u,"
                 "\"early_fragment_tests\":%u,\"post_depth_coverage\":%u",
                 s->fs.writes_depth, s->fs.reads_sample_mask, s->fs.uses_sample_shading,
                 s->fs.early_fragment_tests, s->fs.post_depth_coverage);
   }
   fputs("},\"bindings\":[", f);
   bool comma = false;
   for (unsigned i = 0; i < MAX_BINDINGS; i++) {
      if (!p->bound[i]) continue;
      fprintf(f, "%s{\"index\":%u,\"kind\":\"global64\",\"cbuf\":%u,"
              "\"offset_bytes\":%u,\"width_bytes\":8}", comma ? "," : "", i, ROOT_CBUF, 8*i);
      comma = true;
   }
   fputs("]}\n", f);
   finish(f);
}

int
main(int argc, char **argv)
{
   if (argc != 3 && (argc != 7 || strcmp(argv[3], "--local-size")))
      fail(0, "usage: native-air-backend PROGRAM OUTPUT_DIR [--local-size X Y Z]");
   unsigned local[3];
   if (argc == 7) {
      unsigned threads = 1;
      for (unsigned i = 0; i < 3; ++i) {
         local[i] = number(argv[4+i], 0);
         if (!local[i] || local[i] > (i == 2 ? 64u : 1024u) || threads > 1024u / local[i])
            fail(0, "invalid GA102 threadgroup dimensions");
         threads *= local[i];
      }
   }
   FILE *input = fopen(argv[1], "rb");
   if (!input || chdir(argv[2])) { perror("IR or output directory"); return EXIT_FAILURE; }
   struct nv_device_info dev = {
      .type = NV_DEVICE_TYPE_DIS, .device_id = 0x2206, .sm = 86, .max_warps_per_mp = 48,
      .cls_eng3d = AMPERE_B, .cls_compute = AMPERE_COMPUTE_B
   };
   glsl_type_singleton_init_or_ref();
   struct nak_compiler *nak = nak_compiler_create(&dev);
   if (!nak) fail(0, "NAK compiler creation failed");
   struct program p = {0};
   parse(input, &p, nak, argc == 7 ? local : NULL);
   fclose(input);
   nir_shader *s = p.b.shader;
   if (NIR_DEBUG(NOVALIDATE)) fail(0, "NIR validation is disabled");
   nir_shader_gather_info(s, p.b.impl);
   nir_validate_shader(s, "AIR lowering");
   nak_preprocess_nir(s, nak);
   nak_lower_nir_before_linking(s, nak);
   s->info.io_lowered = true;
   nir_shader_gather_info(s, p.b.impl);
   nir_validate_shader(s, "AIR to NAK");
   nir_validate_ssa_dominance(s, "AIR to NAK");
   FILE *dump = output("nir.txt");
   nir_print_shader(s, dump);
   finish(dump);
   struct nak_fs_key fs_key = {0};
   struct nak_shader_bin *bin = nak_compile_shader(s, true, nak, 0,
                     s->info.stage == MESA_SHADER_FRAGMENT ? &fs_key : NULL, false);
   if (!bin || !bin->code || !bin->code_size || bin->info.stage != s->info.stage ||
       bin->info.sm != dev.sm || !bin->asm_str)
      fail(0, "NAK did not return a valid SM86 binary");
   blob("code.bin", bin->code, bin->code_size);
   blob("nak.asm", bin->asm_str, strlen(bin->asm_str));
   if (bin->info.stage != MESA_SHADER_COMPUTE)
      blob("header.bin", bin->info.hdr, sizeof(bin->info.hdr));
   metadata(&p, &dev, &bin->info);
   nak_shader_bin_destroy(bin);
   ralloc_free(s);
   nak_compiler_destroy(nak);
   glsl_type_singleton_decref();
   return EXIT_SUCCESS;
}
