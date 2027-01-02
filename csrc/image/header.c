/* The start of the image, which instance.go reads. All values are offsets in the image. */
#include "../state.h"

void qjs_enter(control *c, uint64_t (*function)(uint64_t *));
void qjs_resume(control *c);
void qjs_exit(control *c);
extern const char qjs_exports[], qjs_exports_end[], qjs_relocations[], qjs_relocations_end[];

__attribute__((section(".qjs.header"), used)) const struct
{
  char magic[8];
  const void *enter, *resume, *exports, *exports_end, *relocations, *relocations_end;
} qjs_header = {
    "QJSCODE", qjs_enter, qjs_resume, qjs_exports, qjs_exports_end, qjs_relocations, qjs_relocations_end,
};

uint64_t host(int reason, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
  control *shared = CONTROL;
  shared->args[0] = a;
  shared->args[1] = b;
  shared->args[2] = c;
  shared->args[3] = d;
  shared->reason = reason;
#if defined(__aarch64__)
  /* Go can go on in another thread. */
  state *s = STATE;
  if (s->code_writing)
  {
    s->code_writing = false;
    s->code_protect(1);
    qjs_exit(shared);
    s->code_protect(0);
    s->code_writing = true;
    return shared->args[0];
  }
#endif
  qjs_exit(shared);
  return shared->args[0];
}
