/* Developer tools: profiler, debugger, line editor, C output. */
#ifndef QW_TOOLS_H
#define QW_TOOLS_H

#include "vm.h"

void profile_start(int hz);
void profile_stop(void);
void profile_sample(void);
void profile_write_svg(const char *path);

extern bool debug_stepping;
void debug_step(Code *c, int pc, Value *fp);
void debug_enable(void);

char *line_edit(const char *prompt);
void line_history_add(const char *line);
void highlight(StrBuf *out, const char *line, size_t n, long cursor);

bool stack_too_deep(void);
Value repl_env(void);
bool emit_c(const char *source_path, const char *out_path);

#endif
