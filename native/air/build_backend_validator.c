#include "compiler/nir/nir_builder.h"
#include <signal.h>
#include <string.h>
#include <unistd.h>

#ifdef NDEBUG
#error "NIR validation requires assertions"
#endif

static void rejected(int sig)
{
   (void)sig;
   _exit(73);
}

int main(int argc, char **argv)
{
   if (argc > 2 || (argc == 2 && strcmp(argv[1], "invalid-subgroup")))
      return 2;
   glsl_type_singleton_init_or_ref();
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL, "validator");
   if (argc == 2) {
      b.shader->info.max_subgroup_size = 3;
      signal(SIGABRT, rejected);
   }
   nir_validate_shader(b.shader, argc == 2 ? argv[1] : "valid");
   ralloc_free(b.shader);
   glsl_type_singleton_decref();
   return 0;
}
