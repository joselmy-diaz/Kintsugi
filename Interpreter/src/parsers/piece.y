// Precedencias ya definidas en tokens.yinc
%name PieceParser
%include {
    #include "compiler.h"
    #include "Preprocessor.h"
}


%type primary { KValue }
%type expr { KValue }
%type call { KValue }
%type statements { KValue }
%type statement { KValue }
%type assignment { KValue }
%type function_call { KValue }
%type arguments { PieceArgs }
%type array { KValue }
%type member_access { KValue }
%type array_literal { KValue }
%type array_elements { size_t }
%type index_access { KValue }
%type if_statement { KValue }
%type if_cond { size_t }
%type if_then { size_t }
%type while_statement { KValue }
%type while_start { size_t }
%type for_c_start { size_t }
%type for_var { KValue }
%type block { KValue }
%type var_decl { KValue }
%type condition { KValue }
%type function_decl { KValue }
%type function_start { KValue }
%type function_head { KValue }
%type param_list { KValue }
%type param { KValue }
%destructor param { dc_release($$); }
%type pattern_fields { KValue }
%destructor pattern_fields { dc_release($$); }
%type pattern_field { KValue }
%destructor pattern_field { dc_release($$); }
%type pattern_default { KValue }
%destructor pattern_default { dc_release($$); }
%type function_body { KValue }
%type compiler { KValue }

%extra_argument { Compiler* c }

%start_symbol program


// Símbolos abiertos a la vez (llaves, paréntesis...): unos 3 por nivel.
%stack_size 1000
%stack_overflow {
    piece_error(c, "too much nesting here (blocks, calls or parentheses inside each other)");
}

%syntax_error {
    syntaxError(c, yymajor, yyminor);
}


program ::= statements.
program ::= expr EOF.


// Statements - orden importante: assignment antes que expr
simple_statement ::= var_decl.
simple_statement ::= assignment.
// Una expresión suelta (p. ej. una llamada) deja su valor: se descarta.
simple_statement ::= expr. { emitPop(c->bc); }
simple_statement ::= RETURN expr. { emitReturnValue(c); }
simple_statement ::= RETURN. { emitPushNull(c->bc); emitReturnValue(c); }
simple_statement ::= THROW expr. { emitOp(c->bc, OP_THROW); }
simple_statement ::= BREAK.    { emitBreak(c); }
simple_statement ::= CONTINUE. { emitContinue(c); }

// Statements compuestos → NO requieren ;
compound_statement ::= if_statement.
compound_statement ::= while_statement.
compound_statement ::= for_statement.
compound_statement ::= switch_statement.
compound_statement ::= try_statement.
compound_statement ::= function_decl.
compound_statement ::= compiler.

// Statement general
statement ::= simple_statement SEMICOLON.
statement ::= compound_statement.

// Lista de statements
statements ::= statement.
statements ::= statements statement.


compiler ::= COMPILER_DIRECTIVE(B). { preprocessDirectives(B, c); }

// ============================================================================
// DECLARACIÓN DE FUNCIONES - Sistema con marcador de inicio
// ============================================================================

function_head(A) ::= FUNCTION IDENTIFIER(B) LEFT_PAREN. { A = functionNamed(c, B); }

// Funciones como valor: function (a) {...}, (a, b) => expr, x => {...}.
%type anon_head { KValue }
%type anon_start { KValue }
%type arrow_start { KValue }
anon_head(A) ::= FUNCTION LEFT_PAREN. { A = functionTree("expr"); }
anon_start(A) ::= anon_head(H) RIGHT_PAREN LEFT_BRACE. { A = beginFunction(c, H, KV_NULL); }
anon_start(A) ::= anon_head(H) param_list(P) RIGHT_PAREN LEFT_BRACE. { A = beginFunction(c, H, P); }
primary ::= anon_start(F) statements RIGHT_BRACE. { endFunction(c, F); }
primary ::= anon_start(F) RIGHT_BRACE. { endFunction(c, F); }

arrow_start(A) ::= ARROW_OPEN RIGHT_PAREN ARROW. { A = beginFunction(c, functionTree("expr"), KV_NULL); }
arrow_start(A) ::= ARROW_OPEN param_list(P) RIGHT_PAREN ARROW. { A = beginFunction(c, functionTree("expr"), P); }
arrow_start(A) ::= ARROW_PARAM(B) ARROW. { A = beginFunction(c, functionTree("expr"), listWith(KV_NULL, token_value(B))); }
// x => expr: devuelve la expresión.
expr ::= arrow_start(F) expr. [ARROW] { emitReturnValue(c); endFunction(c, F); }
primary ::= arrow_start(F) ARROW_BODY statements RIGHT_BRACE. { endFunction(c, F); }
primary ::= arrow_start(F) ARROW_BODY RIGHT_BRACE. { endFunction(c, F); }

function_start(A) ::= function_head(H) RIGHT_PAREN LEFT_BRACE. { A = beginFunction(c, H, KV_NULL); }
function_start(A) ::= function_head(H) param_list(P) RIGHT_PAREN LEFT_BRACE. { A = beginFunction(c, H, P); }

// Un parámetro es un nombre o un patrón {campo, campo = "por defecto"}
// (un arreglo con los campos).
param(A) ::= IDENTIFIER(B). { A = token_value(B); dc_retain(A); }
// b = 2: un árbol {name, default}.
param(A) ::= pattern_field_default(F). { A = F; }
// ...b: un árbol {name, rest}.
param(A) ::= ELLIPSIS IDENTIFIER(B). { A = paramTree(B, "rest", KV_TRUE); }
param(A) ::= LEFT_BRACE pattern_fields(F) RIGHT_BRACE. { A = F; }
param(A) ::= LEFT_BRACE pattern_fields(F) COMMA RIGHT_BRACE. { A = F; }

pattern_fields(A) ::= pattern_field(F). { A = listWith(KV_NULL, F); dc_release(F); }
pattern_fields(A) ::= pattern_fields(L) COMMA pattern_field(F). { A = listWith(L, F); dc_release(F); }

pattern_field(A) ::= IDENTIFIER(B). { A = paramTree(B, NULL, KV_NULL); }
pattern_field(A) ::= pattern_field_default(F). { A = F; }
%type pattern_field_default { KValue }
%destructor pattern_field_default { dc_release($$); }
pattern_field_default(A) ::= IDENTIFIER(B) ASSIGN pattern_default(D). { A = paramTree(B, "default", D); dc_release(D); }

// Valores por defecto: literales (se evalúan al empezar el cuerpo).
pattern_default(A) ::= STRING(B). { A = token_value(B); dc_retain(A); }
pattern_default(A) ::= NUMBER(B). { A = token_value(B); dc_retain(A); }
pattern_default(A) ::= FLOAT(B).  { A = token_value(B); dc_retain(A); }
pattern_default(A) ::= TRUE.      { A = KV_TRUE; }
pattern_default(A) ::= FALSE.     { A = KV_FALSE; }
pattern_default(A) ::= LEFT_BRACKET RIGHT_BRACKET. { A = dc_array_new(0); }
pattern_default(A) ::= LEFT_BRACE RIGHT_BRACE.     { A = dc_tree_new(); }
pattern_default(A) ::= NULL.                       { A = KV_NULL; }
pattern_default(A) ::= MINUS NUMBER(B). { A = kv_int(-kv_to_int64(token_value(B))); }
pattern_default(A) ::= MINUS FLOAT(B).  { A = kv_double(-kv_to_number(token_value(B))); }

%type param_items { KValue }
%destructor param_items { dc_release($$); }
param_list(A) ::= param_items(P). { A = P; }
param_list(A) ::= param_items(P) COMMA. { A = P; }
param_items(A) ::= param(P). { A = listWith(KV_NULL, P); dc_release(P); }
param_items(A) ::= param_items(L) COMMA param(P). { A = listWith(L, P); dc_release(P); }

function_decl ::= function_start(B) statements RIGHT_BRACE. { endFunction(c, B); }
function_decl ::= function_start(B) RIGHT_BRACE. { endFunction(c, B); }

// Asignación: varname = expr
%type assign_target { KValue }
assign_target(A) ::= member_access(B) ASSIGN. { A = prepareAssign(c, B); }
assignment ::= assign_target(T) expr. { finishAssign(c, T); }
%type compound_target { KValue }
compound_target(A) ::= member_access(B) PLUS_ASSIGN.    { A = compoundPrepare(c, B, OP_ADD); }
compound_target(A) ::= member_access(B) MINUS_ASSIGN.   { A = compoundPrepare(c, B, OP_SUB); }
compound_target(A) ::= member_access(B) STAR_ASSIGN.    { A = compoundPrepare(c, B, OP_MUL); }
compound_target(A) ::= member_access(B) SLASH_ASSIGN.   { A = compoundPrepare(c, B, OP_DIV); }
compound_target(A) ::= member_access(B) PERCENT_ASSIGN. { A = compoundPrepare(c, B, OP_MOD); }
assignment ::= compound_target(T) expr. { compoundFinish(c, T); }
// x++ y x--: solo como sentencia (no dan un valor).
assignment ::= member_access(B) PLUS_PLUS. { emitStep(c, B, OP_ADD); }
assignment ::= member_access(B) MINUS_MINUS. { emitStep(c, B, OP_SUB); }

primary ::= NUMBER(B). {  emitPushValue(c->bc, token_value(B)); }
primary ::= FLOAT(B).  {  emitPushValue(c->bc, token_value(B)); }
stack_value ::= STRING(B). {  emitPushValue(c->bc, token_value(B)); }
primary ::= TRUE.      {  emitPushValue(c->bc, KV_TRUE); }
primary ::= FALSE.     {  emitPushValue(c->bc, KV_FALSE); }
primary ::= NULL.      {  emitPushNull(c->bc); }
primary ::= UNDEFINED. {  emitPushNull(c->bc); }

stack_value ::= array_literal.
primary ::= call.

expr ::= primary.
// Operadores unarios
expr ::= MINUS expr. [UNARY_MINUS] { emitOp(c->bc, OP_NEG); }

expr ::= BANG expr. { emitNot(c); }
// await x: el resultado del waiter x cuando termine (si no es un waiter, x)
expr ::= AWAIT expr. { emitOp(c->bc, OP_AWAIT); }

// Operaciones binarias
expr ::= expr PLUS expr.            { emitOp(c->bc, OP_ADD); }
expr ::= expr MINUS expr.           { emitOp(c->bc, OP_SUB); }
expr ::= expr STAR expr.            { emitOp(c->bc, OP_MUL); }
expr ::= expr SLASH expr.           { emitOp(c->bc, OP_DIV); }
expr ::= expr PERCENT expr.         { emitOp(c->bc, OP_MOD); }
expr ::= expr CARET expr.           { emitOp(c->bc, OP_POW); }
expr ::= expr EQUAL_EQUAL expr.     { emitOp(c->bc, OP_EQ);  }
expr ::= expr BANG_EQUAL expr.      { emitOp(c->bc, OP_NEQ); }
expr ::= expr LESS expr.            { emitOp(c->bc, OP_LT);  }
expr ::= expr GREATER expr.         { emitOp(c->bc, OP_GT);  }
expr ::= expr LESS_EQUAL expr.      { emitOp(c->bc, OP_LTE); }
expr ::= expr GREATER_EQUAL expr.   { emitOp(c->bc, OP_GTE); }
// k in o: o.$has(k). $ no puede ir en un nombre, así que no choca con un campo.
expr ::= expr IN expr. { emitHasKey(c); }

// && y || en cortocircuito, como en JavaScript: dan uno de los operandos
// (null, false, 0 y "" son falsos). a || "x" da a si es verdadero; en JSX,
// {mostrar && <Panel/>} da el elemento o false (que no se pinta).
//   a && b:  a; JZ_KEEP fin; b; fin:     (falso: salta y deja a)
//   a || b:  a; JNZ_KEEP fin; b; fin:    (verdadero: salta y deja a)
%type and_left { size_t }
%type or_left { size_t }

and_left(A) ::= expr AND. { A = emitForwardJump(c, OP_JZ_KEEP); }
expr ::= and_left(L) expr. [AND] { logicEnd(c, L); }

or_left(A) ::= expr OR. { A = emitForwardJump(c, OP_JNZ_KEEP); }
expr ::= or_left(L) expr. [OR] { logicEnd(c, L); }

// a ?? b: a si no es null (0, "" y false se quedan).
%type coalesce_left { size_t }
coalesce_left(A) ::= expr COALESCE. { A = emitElse(c, emitUnlessNull(c)); }
expr ::= coalesce_left(L) expr. [COALESCE] { patchJump(c->bc, L); }


// c ? a : b   ->   c; JZ otro; a; JMP fin; otro: b; fin:
%type tern_cond { size_t }
%type tern_then { size_t }
tern_cond(A) ::= expr QUESTION. { A = emitForwardJump(c, OP_JZ); }
tern_then(A) ::= tern_cond(C) expr COLON. { A = emitElse(c, C); }
expr ::= tern_then(T) expr. [QUESTION] { patchJump(c->bc, T); }

// Acceso a miembros: module.submodule
// member_access: array de nombres (strings) que posee la regla; quien lo
// consume (call, índice) lo emite y lo suelta.
member_access(A) ::= IDENTIFIER(B). { A = listWith(KV_NULL, token_value(B)); }
member_access(A) ::= member_access(B) DOT(D) IDENTIFIER(C). { A = memberOf(c, B, D, C); }


// x[i]: la base se carga ANTES de evaluar el índice; el resultado queda en
// la cima y la ruta siguiente lo marca con true (x[i].campo -> [true, campo]).
index_base ::= member_access(B) LEFT_BRACKET. { emitLoadPath(c, B); dc_release(B); }
member_access(A) ::= index_base expr RIGHT_BRACKET. { emitIndex(c); A = listWith(KV_NULL, KV_TRUE); }

// a?.[i]: null si a es null (sin evaluar i).
%type optional_index { size_t }
optional_index(A) ::= member_access(B) OPTIONAL_DOT LEFT_BRACKET. {
    emitLoadPath(c, B);
    dc_release(B);
    A = emitUnlessNull(c);
}
optional_index(A) ::= stack_value OPTIONAL_DOT LEFT_BRACKET. { A = emitUnlessNull(c); }
stack_value ::= optional_index(I) expr RIGHT_BRACKET. { emitOptionalIndex(c, I); }

// Un valor que ya está en el stack y admite .campo, [i] y (args):
// f(x).campo, (expr)[0], a.filter(f).map(g), (x => x)(1).
stack_value ::= paren_call.
stack_value ::= LEFT_PAREN expr RIGHT_PAREN.
primary ::= stack_value.
member_access(A) ::= stack_value DOT(D) IDENTIFIER(C). { A = memberOf(c, listWith(KV_NULL, KV_TRUE), D, C); }
index_base ::= stack_value LEFT_BRACKET.

// Llamadas: la función se carga antes que los argumentos (OP_CALL argc).
// o.nombre(args) es un método (OP_CALL_METHOD nombre argc): se carga el
// objeto; un arreglo o un texto usan sus métodos (map, split...), y si no,
// se llama al campo, como antes.
%type call_start { KValue }
%destructor call_start { dc_release($$); }
call_start(A) ::= member_access(B) LEFT_PAREN. { A = callStart(c, B); }
// o?.f(x) y f?.(x): null si lo de delante es null (sin evaluar x).
call_start(A) ::= member_access(B) OPTIONAL_DOT(O) LEFT_PAREN. { A = optionalCallStart(c, B, O); }
call_start(A) ::= stack_value OPTIONAL_DOT LEFT_PAREN. { A = callUnlessNull(c, KV_NULL); }
call_start(A) ::= stack_value LEFT_PAREN. { A = KV_NULL; }

arguments(A) ::= expr. { memset(&A, 0, sizeof A); argumentAdd(c, &A, false); }
arguments(A) ::= ELLIPSIS expr. { memset(&A, 0, sizeof A); argumentAdd(c, &A, true); }
arguments(A) ::= arguments(L) COMMA expr. { A = L; argumentAdd(c, &A, false); }
arguments(A) ::= arguments(L) COMMA ELLIPSIS expr. { A = L; argumentAdd(c, &A, true); }

paren_call ::= call_start(S) RIGHT_PAREN. { emitCallTo(c, S, NULL); }
paren_call ::= call_start(S) arguments(C) RIGHT_PAREN. { emitCallTo(c, S, &C); }
paren_call ::= call_start(S) arguments(C) COMMA RIGHT_PAREN. { emitCallTo(c, S, &C); }

// Sin paréntesis es solo el valor: una función se puede pasar sin llamarla.
call ::= member_access(B). { emitLoadPath(c, B); dc_release(B); }

// Arrays literales: [1, 2, 3]. MAKE_ARRAY lleva la cuenta en un byte: un
// literal de más de 255 elementos se arma por trozos de 255 que se unen con
// ADD (que concatena arreglos). Antes la cuenta se cortaba a 8 bits: [0..299]
// daba 44 elementos y dejaba 256 valores en la pila
// (docs/implementation/seguridad-memoria.md, hallazgo 2).
%type array_spread { size_t }
array_spread(A) ::= ELLIPSIS. { A = arrayFlush(c, 0); }
array_spread(A) ::= array_elements(L) COMMA ELLIPSIS. { A = arrayFlush(c, L); }
array_elements(A) ::= expr. { A = 1; }
array_elements(A) ::= array_spread(S) expr. { emitArraySpread(c); A = S; }
array_elements(A) ::= array_elements(L) COMMA expr. { A = arrayElement(c, L); }

array_literal ::= LEFT_BRACKET RIGHT_BRACKET. { arrayFinish(c, 0); }
array_literal ::= LEFT_BRACKET array_elements(B) RIGHT_BRACKET. { arrayFinish(c, B); }
array_literal ::= LEFT_BRACKET array_elements(B) COMMA RIGHT_BRACKET. { arrayFinish(c, B); }

// Objetos literales: {hola: "mundo", "num": 42}. Las claves se apilan como
// strings y MAKE_OBJECT arma el árbol con los pares.
%type obj_elements { size_t }
obj_key ::= IDENTIFIER(B). { emitPushValue(c->bc, token_value(B)); }
obj_key ::= STRING(B).     { emitPushValue(c->bc, token_value(B)); }
// {[k]: v}: la clave es siempre un texto ({[3]: v} es {"3": v}).
obj_key ::= KEY_OPEN expr RIGHT_BRACKET. { emitPushText(c, ""); emitOp(c->bc, OP_ADD); }
%type obj_spread { size_t }
obj_spread(A) ::= ELLIPSIS. { A = objectSpreadOpen(c, 0); }
obj_spread(A) ::= obj_elements(L) COMMA ELLIPSIS. { A = objectSpreadOpen(c, L); }
obj_elements(A) ::= obj_spread(S) expr. { emitMergeFields(c); A = S; }
obj_elements(A) ::= obj_key COLON expr. { A = 1; }
obj_elements(A) ::= obj_elements(L) COMMA obj_key COLON expr. { A = L + 1; }
obj_literal ::= LEFT_BRACE RIGHT_BRACE. { emitMakeObject(c->bc, 0); }
obj_literal ::= LEFT_BRACE obj_elements(N) RIGHT_BRACE. { emitObjectLiteral(c, N); }
obj_literal ::= LEFT_BRACE obj_elements(N) COMMA RIGHT_BRACE. { emitObjectLiteral(c, N); }
stack_value ::= obj_literal.

// ============================================================================
// CONTROL DE FLUJO
// ============================================================================

condition ::= expr.
block ::= LEFT_BRACE statements RIGHT_BRACE.
block ::= LEFT_BRACE RIGHT_BRACE.

// IF/ELSE: emite JZ, parchea saltos
if_cond(A) ::= IF LEFT_PAREN condition RIGHT_PAREN. { A = emitForwardJump(c, OP_JZ); }
if_then(A) ::= if_cond(I) block. { A = emitElse(c, I); }
if_statement ::= if_cond(I) block. { patchJump(c->bc, I); }
if_statement ::= if_then(T) ELSE block. { patchJump(c->bc, T); }
if_statement ::= if_then(T) ELSE if_statement. { patchJump(c->bc, T); }

// ============================================================================
// WHILE
//   inicio: condición; JZ salida; cuerpo; JMP inicio; salida:
// ============================================================================

while_start(A) ::= WHILE LEFT_PAREN. { A = getCurrentOffset(c->bc); }
while_cond ::= while_start(S) condition RIGHT_PAREN. { loopBegin(c, S, emitForwardJump(c, OP_JZ)); }
while_statement ::= while_cond block. { loopRepeat(c); }

// ============================================================================
// FOR-IN: for (x in lista) { ... }   (también sin paréntesis)
//   lista; ITER; PUSH 0; paso: FOR x -> fin; cuerpo; JMP paso; fin: POP; POP
// El array y el índice viajan en el stack durante el bucle. Se recorre un
// arreglo, las claves de un objeto, los caracteres de un texto o 0..n-1.
// ============================================================================

for_var(A) ::= IDENTIFIER(B).       { A = B; }
for_var(A) ::= VAR IDENTIFIER(B).   { A = B; }
for_var(A) ::= LET IDENTIFIER(B).   { A = B; }
for_var(A) ::= CONST IDENTIFIER(B). { A = B; }

for_in_iterable ::= expr. { emitOp(c->bc, OP_ITER); emitPushValue(c->bc, kv_int(0)); }
for_in_head ::= FOR LEFT_PAREN for_var(V) IN for_in_iterable RIGHT_PAREN. { forIn(c, token_text(V)); }
for_in_head ::= FOR for_var(V) IN for_in_iterable. { forIn(c, token_text(V)); }

// for (k, v in o): recorre o.$entries(), pares [clave, valor] (en un arreglo o
// un texto, [índice, valor]).
for_in_pairs ::= expr. {
    emitHiddenMethod(c, "$entries", 0);
    emitOp(c->bc, OP_ITER);
    emitPushValue(c->bc, kv_int(0));
}
for_in_head ::= FOR LEFT_PAREN for_var(K) COMMA IDENTIFIER(V) IN for_in_pairs RIGHT_PAREN. { forPair(c, K, V); }
for_in_head ::= FOR for_var(K) COMMA IDENTIFIER(V) IN for_in_pairs. { forPair(c, K, V); }

for_statement ::= for_in_head block. {
    loopRepeat(c);     // la salida y los break llegan aquí
    emitPop(c->bc);    // índice
    emitPop(c->bc);    // array
}

// ============================================================================
// FOR de C: for (var i = 0; i < n; i = i + 1) { ... }
//   init; cond: condición; JZ fin; JMP cuerpo; paso: paso; JMP cond;
//   cuerpo: ...; JMP paso; fin:
// El paso se compila antes que el cuerpo (se lee antes), por eso los saltos.
// ============================================================================

for_init ::= .
for_init ::= var_decl.
for_init ::= assignment.

for_step ::= .
for_step ::= assignment.
for_step ::= expr. { emitPop(c->bc); }

for_c_start(A) ::= FOR LEFT_PAREN for_init SEMICOLON. { A = getCurrentOffset(c->bc); }
for_c_cond ::= for_c_start(S) condition SEMICOLON. { forCondition(c, S, true); }
for_c_cond ::= for_c_start(S) SEMICOLON. { forCondition(c, S, false); }
for_c_head ::= for_c_cond for_step RIGHT_PAREN. { forStepEnd(c); }
for_statement ::= for_c_head block. { loopRepeat(c); }

// ============================================================================
// SWITCH: switch (v) { case a: case b: ... default: ... }   (ver PieceSwitch)
// Sugar.c marca switch, case y default; fuera de ahí son nombres normales.
// ============================================================================

switch_head ::= SWITCH LEFT_PAREN expr RIGHT_PAREN LEFT_BRACE. { switchBegin(c); }
switch_case ::= CASE. { switchCase(c); }
switch_label ::= switch_case expr COLON. { switchCaseEnd(c); }
switch_label ::= DEFAULT COLON. { switchDefault(c); }
switch_labels ::= switch_label.
switch_labels ::= switch_labels switch_label.
switch_body ::= switch_labels. { switchBody(c); }
switch_group ::= switch_body statements. { emitBreak(c); }
switch_group ::= switch_body block. { emitBreak(c); }
switch_group ::= switch_body block BREAK SEMICOLON. { emitBreak(c); }
switch_groups ::= switch_group.
switch_groups ::= switch_groups switch_group.
switch_statement ::= switch_head RIGHT_BRACE. { switchEnd(c); }
switch_statement ::= switch_head switch_groups RIGHT_BRACE. { switchEnd(c); }
// Las últimas etiquetas, sin cuerpo: no hacen nada.
switch_statement ::= switch_head switch_body RIGHT_BRACE. { emitBreak(c); switchEnd(c); }
switch_statement ::= switch_head switch_groups switch_body RIGHT_BRACE. { emitBreak(c); switchEnd(c); }

// ============================================================================
// TRY: try { ... } catch (e) { ... }   (Sugar.c marca try, catch y throw)
//   TRY catch; cuerpo; END_TRY; JMP fin; catch: e = Pop; cuerpo; fin:
// ============================================================================

%type try_start { size_t }
%type try_body { size_t }
%type catch_head { size_t }
try_start(A) ::= TRY. { A = tryBegin(c); }
try_body(A) ::= try_start(S) block CATCH. { A = tryEnd(c, S); }   // aquí el error está en la pila
catch_head(A) ::= try_body(B) LEFT_PAREN IDENTIFIER(N) RIGHT_PAREN. { declareVar(c, N, false); A = B; }
catch_head(A) ::= try_body(B). { emitPop(c->bc); A = B; }
try_statement ::= catch_head(E) block. { patchJump(c->bc, E); }

// ============================================================================
// DECLARACIONES: var/let/const
// ============================================================================

// Declaraciones: siempre en el ámbito actual (locales dentro de una función).
var_decl ::= VAR IDENTIFIER(B) ASSIGN expr.   { declareVar(c, B, false); }
var_decl ::= LET IDENTIFIER(B) ASSIGN expr.   { declareVar(c, B, false); }
var_decl ::= CONST IDENTIFIER(B) ASSIGN expr. { declareVar(c, B, true); }
var_decl ::= VAR IDENTIFIER(B). { declareEmpty(c, token_text(B)); }
var_decl ::= LET IDENTIFIER(B). { declareEmpty(c, token_text(B)); }

// ============================================================================
// FIN DE GRAMÁTICA
// ============================================================================
