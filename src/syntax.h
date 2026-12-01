/* Scope sets, binding resolution and syntax-rules. */
#ifndef QW_SYNTAX_H
#define QW_SYNTAX_H

#include "ast.h"

/* T_IDENT: f[0] symbol, f[1] scope set (sorted vector of fixnums).
 * T_BINDING: f[0] scope set, f[1] denotation, f[2] #t when local.
 * T_MACRO: f[0] literals, f[1] rules, f[2] ellipsis, f[3] definition scope.
 * Denotations: T_CELL global, T_MACRO, core form (character), Var* (fixnum). */
#define is_ident(v) has_type(v, T_IDENT)
#define ident_symbol(v) (obj(v)->f[0])
#define ident_scopes(v) (obj(v)->f[1])
#define denotes_local(d) is_fix(d)
#define denotes_core(d) is_char(d)

enum Core {
  C_QUOTE = 1, C_QUASIQUOTE, C_LAMBDA, C_DEFINE, C_SET, C_IF, C_BEGIN, C_LET, C_LETSTAR,
  C_LETREC, C_LETRECSTAR, C_AND, C_OR, C_WHEN, C_UNLESS, C_COND, C_DEFINE_SYNTAX,
  C_LET_SYNTAX, C_LETREC_SYNTAX, C_DEFINE_RECORD, C_DEFINE_VALUES, C_INCLUDE,
  C_INCLUDE_CI, C_COND_EXPAND, C_SYNTAX_ERROR, C_IMPORT, C_DEFINE_LIBRARY,
  C_SYNTAX_RULES, C_ELSE, C_ARROW, C_ELLIPSIS, C_UNDERSCORE, C_UNQUOTE,
  C_UNQUOTE_SPLICING
};

Value new_scope(void);
Value scope_set(Value scope);
Value scopes_add(Value set, Value scope);
Value scopes_remove(Value set, Value scope);
Value add_scope(Value stx, Value scope);
Value make_ident(Value symbol, Value scopes);
Value datum_to_syntax(Value datum, Value scopes);
Value syntax_to_datum(Value stx);
void bind_ident(Value ident, Value denotation, bool local);
void clear_local_bindings(void);
Value resolve(Value ident);      /* denotation or V_FALSE */
Value exact_binding(Value ident); /* binding with this very scope set, or V_FALSE */
bool same_binding(Value a, Value b);
bool core_is(Value stx, int code); /* identifier denoting that core form */
Value make_macro(Value spec, Value def_scope);
Value apply_macro(Value macro, Value form);
_Noreturn void syntax_error(const char *msg, Value form);
void register_env_scope(Value scope, Value env);
Value env_for_scopes(Value scopes);
Value syntax_all_bindings(Value scope);

#endif
