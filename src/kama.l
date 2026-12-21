%{
#include <string>
#include <memory>
#include <cctype>
#include <cstring>
#include "kama.parser.hpp"

/* Each macro records the token's END position (one past its last column) after advancing, alongside the
 * START it already tracked — so an AST node built at reduction time can carry a [start,end) range, not
 * just a point (LSP source spans, T3). End line == start line for these single-line tokens.
 * STAMP_YYLLOC also publishes that [start,end) into Bison's per-token yylloc (%locations, M0), so the
 * parser reconstructs an accurate span for every rule (@$) instead of reading the lexer counter at reduce
 * time (which lags by one lookahead token). */
#define STAMP_YYLLOC  yylloc->first_line   = yyextra->codeGenContext->line;    \
                      yylloc->first_column = yyextra->codeGenContext->col;     \
                      yylloc->last_line    = yyextra->codeGenContext->endLine; \
                      yylloc->last_column  = yyextra->codeGenContext->endCol;

#define SAVE_TOKEN_FROM_BUFFER(l)  MARK_CODE; \
                                   yyextra->next_column_number += l; \
                                   yyextra->codeGenContext->endLine = yyextra->next_line_number; \
                                   yyextra->codeGenContext->endCol  = yyextra->next_column_number; \
                                   STAMP_YYLLOC \
                                   yylval->string = yyextra->workString; \
                                   yyextra->workString = NULL;

#define SAVE_TOKEN(src, leng, l)  MARK_CODE; \
                                  yyextra->codeGenContext->line = yyextra->next_line_number; \
                                  yyextra->codeGenContext->col = yyextra->next_column_number; \
                                  yyextra->next_column_number += l; \
                                  yyextra->codeGenContext->endLine = yyextra->next_line_number; \
                                  yyextra->codeGenContext->endCol  = yyextra->next_column_number; \
                                  STAMP_YYLLOC \
                                  yylval->string = std::make_shared<std::string>(src, leng); \
                                  yyextra->codeGenContext->noteToken(yylval->string);

#define RETURN_TOKEN(t, l)   MARK_CODE; \
                             yyextra->codeGenContext->line = yyextra->next_line_number; \
                             yyextra->codeGenContext->col = yyextra->next_column_number; \
                             yyextra->next_column_number += l; \
                             yyextra->codeGenContext->endLine = yyextra->next_line_number; \
                             yyextra->codeGenContext->endCol  = yyextra->next_column_number; \
                             STAMP_YYLLOC \
                             return yylval->token = t;

/* Record an identifier spelling for closure pruning (kama.ast.h CompilationUnit::identTokens). The set
 * is a deliberate OVER-approximation of what the file references — a local named `sort` counts, and the
 * only cost is one extra translation unit kept. Under-approximating is what would be fatal, so this must
 * fire on EVERY rule that can carry a reference.
 *
 * There are THREE such rules, not two: `grep -n '{identifier}' kama.l`. The easy one to miss is the
 * STRING_TAG rule (`{identifier}/\"`), which returns its token directly instead of going through
 * getToken — and a string tag IS an unqualified reference to a sibling top-level function
 * (`resolveFunc(*is->tag, nullptr)` in kama.cemit.cpp; `html`/`sql`/`stripIndent` live in
 * lib/std/fmt/tags.kama). Hooking getToken alone would silently drop it.
 *
 * Keywords are skipped — not for correctness (no keyword can be a top-level declared name, so recording
 * them would only waste memory) but because `getToken` has already classified the spelling, so the test
 * is free. The STRING_TAG rule has no such classification and records unconditionally; a tag is an
 * identifier by construction.
 *
 * A construct that requires a library seam WITHOUT naming anything — `spawn`, `parallel_for` — cannot be
 * handled here, and trying was the first thing that failed. The `spawn` sits in the importing program, not
 * in the module being pruned, and the requirement is program-wide, so no per-import closure can see it.
 * The provider is marked unprunable instead; see harvestUnitFacts in kama.ast.h. */
#define RECORD_IDENT(src, leng)  yyextra->identTokens.emplace(src, leng)

/* Mark line L with `bit` (1 = code, 2 = comment) — see LexerInstanceData::lineFlags. */
#define MARK_LINE(L, bit)  do { int _l = (L); \
                                if (_l > 0) { \
                                    if ((int)yyextra->lineFlags.size() <= _l) yyextra->lineFlags.resize(_l + 64, 0); \
                                    yyextra->lineFlags[_l] |= (bit); \
                                } } while (0)
#define MARK_CODE          MARK_LINE(yyextra->next_line_number, 1)

/* kama reserves every C keyword (SPEC.md § Modules), so a spelling that would lex as an
 * identifier but IS one is rejected here, at the single point where a spelling becomes a name.
 *
 * ⚠️ It rides on the identifier RULES, and there are THREE of them — see the note above; the easy miss is
 * the STRING_TAG rule, which returns its token directly instead of going through `getToken`. A reserved
 * word is reserved everywhere a name can appear, so all three carry this.
 *
 * The rules fire on every OCCURRENCE, not just the declaration, so `reservedReported` keeps it to one
 * error per spelling per file. Lexing continues (handleError accumulates) so a file naming two reserved
 * words reports both rather than one at a time. */
/* ...and `__` INSIDE a name (KR-88). kama joins scopes with `__` in the C it emits (`kF_main__helper`,
   `geo__area`), so a local `Fmain__helper` spelled a file-private function's C name — kama accepted it
   and clang refused the call. A LEADING `__` stays legal (`__ok` emits `k___ok`, which no scope forms). */
#define RESERVED_CHECK(src)                                                       \
    do {                                                                          \
        if (cIsReservedWord(src) && yyextra->reservedReported.insert(src).second)  \
            error(cReservedWhy(src).c_str(), yyscanner);                          \
        else if (hasInnerDoubleUnderscore(src) && yyextra->reservedReported.insert(src).second) \
            error(("`" + std::string(src) + "` has `__` inside it — kama joins scopes with `__` in the C it "  \
                   "emits, so such a name could spell another declaration's C name. A name may START with "  \
                   "`__`, not contain one; pick another name").c_str(), yyscanner);          \
    } while (0)

#define YY_EXTRA_TYPE struct LexerInstanceData *

static int getToken(const char *);
static int contextualWord(int t, char hold, const char* after, struct LexerInstanceData* data);
static bool sharedMarker(char hold, const char* after);
bool cIsReservedWord(const char *);
bool hasInnerDoubleUnderscore(const char *s)   /* `__` after the leading underscores */
{
  while (*s == '_') ++s;
  return strstr(s, "__") != nullptr;
}
bool hasEdgeUnderscore(const char *s)          /* a `_` at either end (KR-300) */
{
  const size_t n = strlen(s);
  return n && (s[0] == '_' || s[n - 1] == '_');
}
static std::string cReservedWhy(const std::string&);
char getSimpleEscape(const char* input, int index);
std::string hexToUTF8(unsigned cp);
bool scalarEscape(unsigned cp, int column, yyscan_t scanner);
unsigned decodeUTF8Codepoint(const char* bytes, int len);

void error(const char *, yyscan_t scanner);
%}

%option extra-type="struct LexerInstanceData *"
%option 8bit reentrant bison-bridge bison-locations
%option never-interactive
%option warn nodefault
%option stack
%option noyywrap nounistd nounput noinput noyy_top_state


new_line                    \n
white_space                 [ \t\r]

reserved_preprocessor       ^[ \t]*#(region|endregion).*

single_line_comment         "//".*
multi_line_comment_start    "/*"
multi_line_comment_end      "*/"

dec_digit                   [0-9]
hex_digit                   [0-9A-Fa-f]
oct_digit                   [0-7]
based_digit                 [0-9A-Za-z]
int_suffix                  u?i(8|16|32|64)
  /* Digit separators (0.9.227): an underscore BETWEEN two digits of a run is ignored — `1_000_000`,
     `0xFFFF_0000`, `0b1010_0101_2`, `1_000.5`. The run shape `{d}+(_{d}+)*` is what makes the rule
     "between two digits": `1__0`, `10_` and `0x_F` do not lex as one literal and fall to a parse error
     (tests/xfail/digit_sep_*). A based literal's BASE TAIL is still `_<2..32>` after the last run, so the
     parser splits at the LAST underscore, not the first. The parser strips the separators before
     strtoull/strtod (stripDigitSeps in kama.y); the token keeps the source spelling for diagnostics. */
dec_run                     {dec_digit}+(_{dec_digit}+)*
dec_literal_no_suffix       {dec_run}
  /* A leading `0` on a multi-digit integer is REFUSED, not read as decimal: C, Go and Node read `0644` as
     octal 420, so a mode or an address pasted from them would silently mean something else. Octal is
     `0o644`. Listed before the decimal rules so an equal-length match lands here (tests/xfail/leading_zero_*). */
leading_zero_no_suffix      0_?{dec_run}
hex_literal_no_suffix       0[xX]{hex_digit}+(_{hex_digit}+)*
oct_literal_no_suffix       0[oO]{oct_digit}+(_{oct_digit}+)*
based_literal_no_suffix     0[bB]{based_digit}+(_{based_digit}+)*_([1-2][0-9]|[3][0-2]|[2-9])
dec_literal                 {dec_literal_no_suffix}{int_suffix}
hex_literal                 {hex_literal_no_suffix}{int_suffix}
oct_literal                 {oct_literal_no_suffix}{int_suffix}
based_literal               {based_literal_no_suffix}{int_suffix}

exponent                    [eE][+\-]?{dec_digit}+
  /* Two forms, matching Swift and Zig exactly: `digits.digits` with an optional exponent, or `digits`
     with a REQUIRED exponent (`1e10` — the exponent marker already makes it unmistakably a float).
     A dot still needs digits on BOTH sides, so `1.` and `.5` stay rejected: those are the error-prone
     spellings (`.5` reads as a stray member access, `1.` as an unfinished expression), and rejecting
     them is ordinary — Swift, Zig and Rust do. Rejecting `1e10`, which kama used to do, is not: no
     mainstream language does, and it blocked pasting constants from C headers and datasheets.
     ⚠️ These used to be two macros, and the exponent one accepted only a SINGLE leading digit — so
     `12.5` lexed but `12.5e10` did not, while non-normalized `0.0001e10` was fine. One macro can't
     drift that way. See docs/SPEC.md "Numeric literals". */
float_literal_no_suffix     ({dec_run}\.{dec_run}{exponent}?|{dec_run}{exponent})
float_literal32             {float_literal_no_suffix}f(32)
float_literal64             {float_literal_no_suffix}f(64)

single_char                 [^\\\']
simple_esc_seq              \\[\'\"\\0abfnrtv$]
simple_esc_seq_literal      \'{simple_esc_seq}\'
single_char_literal         \'{single_char}\'

  /* Range: U+0000 - U+10FFFF (1-6 hex digits). Used in string literals and, as `'\u{…}'`, as a `char`. */
uni_codepoint_esc_seq       \\u\{{hex_digit}{1,6}\}
uni_codepoint_char_literal  \'{uni_codepoint_esc_seq}\'

  /* A single multibyte UTF-8 codepoint written directly as a `char` literal (`'é'`, `'😀'`): 2–4 bytes =
     one scalar value. Overlong / surrogate / out-of-range forms are decoded then rejected in the action. */
utf8_cont                   [\x80-\xBF]
utf8_multibyte              [\xC2-\xDF]{utf8_cont}|[\xE0-\xEF]{utf8_cont}{2}|[\xF0-\xF4]{utf8_cont}{3}
multibyte_char_literal      \'{utf8_multibyte}\'
single_string_char          [^\\\"]
regular_string_start        \"
regular_string_end          \"

single_verbatim_char        [^\"]
quote_esc_seq               \"\"
verbatim_string_start       @\"
verbatim_string_end         \"

letter_char                 [A-Za-z]
ident_char                  {dec_digit}|{letter_char}|"_"
identifier                  ({letter_char}|"_"){ident_char}*

%x IN_COMMENT IN_VERBATIM_STRING IN_REGULAR_STRING IN_INTERP_HOLE IN_INTERP_SPEC

%%

  /* #region / #endregion, as in C#, so an IDE can fold. The pattern names those two words on purpose
     and is NOT the wider `^[ \t]*#.*` it used to be: `#` now opens a compile-time argument list
     (`buf#(4)`), and a wrapped list can start a line. Flex takes the LONGEST match, so the wide
     pattern would swallow such a line whole and always beat the `"#"` rule below. */
{reserved_preprocessor}                        { /* ignore */ }
{white_space}                                  { ++(yyextra->next_column_number); /* a byte is a column — a tab too, as the language server counts */ }
{new_line}                                     { ++(yyextra->next_line_number); yyextra->next_column_number = KAMA_LEXERINSTANCE_DEFAULT_COLUMN_ONE; }

{single_line_comment}                          { MARK_LINE(yyextra->next_line_number, 2); /* ignored, but counted */ }

{multi_line_comment_start}                     { MARK_LINE(yyextra->next_line_number, 2); yy_push_state(IN_COMMENT, yyscanner); yyextra->next_column_number += 2; }
<IN_COMMENT>.                                  { ++(yyextra->next_column_number); }
<IN_COMMENT>{new_line}                         { ++(yyextra->next_line_number); yyextra->next_column_number = KAMA_LEXERINSTANCE_DEFAULT_COLUMN_ONE;
                                                 MARK_LINE(yyextra->next_line_number, 2); }
<IN_COMMENT>{multi_line_comment_end}           { yy_pop_state(yyscanner); yyextra->next_column_number += 2; }
<IN_COMMENT><<EOF>>                            { 
                                                 error("unexpected end of file lexing multi-line comment", yyscanner);
                                                 yyterminate();   /* stop — else flex re-matches <<EOF>> at EOF forever */
                                               }

{verbatim_string_start}                        { 
                                                 MARK_CODE;   /* the OPENING line; each further line marks its own */
                                                 yy_push_state(IN_VERBATIM_STRING, yyscanner); 
                                                 yyextra->codeGenContext->col = yyextra->next_column_number;
                                                 yyextra->next_column_number += 2; 
                                                 yyextra->workString = std::make_shared<std::string>();
                                               }
<IN_VERBATIM_STRING>{new_line}                 { 
                                                 ++(yyextra->next_line_number); 
                                                 yyextra->next_column_number = KAMA_LEXERINSTANCE_DEFAULT_COLUMN_ONE; 
                                                 MARK_CODE;   /* inside a string: content, not a blank line */
                                                 yyextra->workString->append("\n");
                                               }
<IN_VERBATIM_STRING>{single_verbatim_char}     { 
                                                 ++(yyextra->next_column_number);
                                                 yyextra->workString->append(yytext);
                                               }
<IN_VERBATIM_STRING>{quote_esc_seq}            {
                                                 yyextra->next_column_number += 2;
                                                 yyextra->workString->append("\"");
                                               }
<IN_VERBATIM_STRING>{verbatim_string_end}      { 
                                                 yy_pop_state(yyscanner);
                                                 SAVE_TOKEN_FROM_BUFFER(1);
                                                 return STRING_LITERAL; 
                                               }
<IN_VERBATIM_STRING><<EOF>>                    { 
                                                  error("unexpected end of file lexing verbatim string", yyscanner);
                                                  yyterminate();   /* stop — else flex re-matches <<EOF>> at EOF forever */
                                               }

{leading_zero_no_suffix}{int_suffix}?          { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); error("a leading 0 does not mean octal in kama — write 0o… for octal, or drop the 0", yyscanner); return DEC_LITERAL_NO_SUFFIX; }
{dec_literal_no_suffix}                        { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return DEC_LITERAL_NO_SUFFIX; }
{hex_literal_no_suffix}                        { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return HEX_LITERAL_NO_SUFFIX; }
{oct_literal_no_suffix}                        { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return OCT_LITERAL_NO_SUFFIX; }
{based_literal_no_suffix}                      { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return BASED_LITERAL_NO_SUFFIX; }
{dec_literal}                                  { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return DEC_LITERAL; }
{hex_literal}                                  { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return HEX_LITERAL; }
{oct_literal}                                  { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return OCT_LITERAL; }
{based_literal}                                { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return BASED_LITERAL; }

{float_literal_no_suffix}                      { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return FLOAT_LITERAL_NO_SUFFIX; }
{float_literal32}                              { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return FLOAT_LITERAL_32; }
{float_literal64}                              { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return FLOAT_LITERAL_64; }

  /* A `char` literal carries its Unicode scalar value (codepoint) as a decimal string; the parser
     builds a CharNode from it. ASCII `'a'` and simple escapes are one byte = one codepoint; `'\u{…}'`
     is the hex codepoint; a multibyte source char (`'é'`, `'😀'`) is decoded from its UTF-8 bytes.
     `char` is exactly one scalar value — a multi-codepoint grapheme is a string, not a char. */
{simple_esc_seq_literal}                       { unsigned cp = (unsigned char)getSimpleEscape(yytext, 2); std::string s = std::to_string(cp); SAVE_TOKEN(s.c_str(), s.size(), yyleng); return CHARACTER_LITERAL; }
{single_char_literal}                          { unsigned cp = (unsigned char)yytext[1]; std::string s = std::to_string(cp); SAVE_TOKEN(s.c_str(), s.size(), yyleng); return CHARACTER_LITERAL; }
{uni_codepoint_char_literal}                   { unsigned cp = (unsigned)strtoul(&(yytext[4]), NULL, 16); scalarEscape(cp, yyextra->next_column_number + 1, yyscanner); std::string s = std::to_string(cp); SAVE_TOKEN(s.c_str(), s.size(), yyleng); return CHARACTER_LITERAL; }
{multibyte_char_literal}                       { unsigned cp = decodeUTF8Codepoint(&(yytext[1]), yyleng - 2); std::string s = std::to_string(cp); SAVE_TOKEN(s.c_str(), s.size(), yyleng); return CHARACTER_LITERAL; }

{regular_string_start}                         {
                                                 MARK_CODE;   /* see the verbatim opener */
                                                 yy_push_state(IN_REGULAR_STRING, yyscanner);
                                                 yyextra->codeGenContext->col = yyextra->next_column_number;
                                                 yyextra->next_column_number += 1;
                                                 yyextra->workString = std::make_shared<std::string>();
                                                 yyextra->strInterp = false;   // set true on the first interpolation hole
                                               }
  /* Interpolation hole opener: emit the literal chunk accumulated so far as an ISTR_CHUNK, then lex the hole
     in IN_INTERP_HOLE until the closer. Longest-match beats single_string_char. A lone dollar (not followed
     by a brace) and an escaped dollar stay literal via single_string_char / simple_esc_seq. */
<IN_REGULAR_STRING>"${"                         {
                                                 yyextra->strInterp = true;
                                                 yy_push_state(IN_INTERP_HOLE, yyscanner);
                                                 SAVE_TOKEN_FROM_BUFFER(2);
                                                 return ISTR_CHUNK;
                                               }
  /* A raw newline inside a plain string. It MUST come before {single_string_char}, which also matches
     `\n` — both are one character, so flex breaks the tie by rule order, and without this rule the
     newline was consumed as ordinary content and the line counter never advanced.
     That made every diagnostic AFTER a multi-line literal fire that many lines EARLY, and the deficit
     accumulated over every literal in the file: a parse error 27 lines below a WGSL shader was reported
     27 lines above the mistake, on a line holding valid code. The column stayed right, which is what
     made it read as a compiler fault rather than an offset.
     Multi-line plain strings are a FEATURE, not an accident — `stripIndent"…"` exists to dedent one
     (SPEC, *Interpolation*), and kama's own WebGPU example holds a ten-line shader — so counting the
     newline is the fix and rejecting it is not. Every other state that can span lines already had this
     rule (IN_COMMENT, IN_VERBATIM_STRING, IN_INTERP_HOLE); the plain-string state was the only one
     without it. Appends `yytext` so the string's VALUE is byte-identical to before. */
<IN_REGULAR_STRING>{new_line}                  {
                                                 ++(yyextra->next_line_number);
                                                 yyextra->next_column_number = KAMA_LEXERINSTANCE_DEFAULT_COLUMN_ONE;
                                                 MARK_CODE;   /* inside a string: content, not a blank line */
                                                 yyextra->workString->append(yytext);
                                               }
<IN_REGULAR_STRING>{single_string_char}        {
                                                 ++(yyextra->next_column_number);
                                                 yyextra->workString->append(yytext);
                                               }
<IN_REGULAR_STRING>{simple_esc_seq}            {
                                                 yyextra->next_column_number += 2;
                                                 char c = getSimpleEscape(yytext, 1);
                                                 yyextra->workString->append(&c, 1);
                                               }
<IN_REGULAR_STRING>{uni_codepoint_esc_seq}     {
                                                 unsigned cp = (unsigned)strtoul(&(yytext[3]), NULL, 16);
                                                 if (scalarEscape(cp, yyextra->next_column_number, yyscanner))
                                                     yyextra->workString->append(hexToUTF8(cp));
                                                 yyextra->next_column_number += yyleng;
                                               }
<IN_REGULAR_STRING>{regular_string_end}        {
                                                 bool interp = yyextra->strInterp;
                                                 yy_pop_state(yyscanner);
                                                 SAVE_TOKEN_FROM_BUFFER(1);
                                                 // An interpolated string's closing `"` emits the final (tail) chunk;
                                                 // a plain string emits STRING_LITERAL as before.
                                                 return interp ? ISTR_CHUNK : STRING_LITERAL;
                                               }
<IN_REGULAR_STRING>.                           { error("unexpected character lexing string", yyscanner); }
<IN_REGULAR_STRING><<EOF>>                     {
                                                  error("unexpected end of file lexing string", yyscanner);
                                                  yyterminate();   /* stop — else flex re-matches <<EOF>> at EOF forever */
                                               }

  /* Interpolation hole `${ … }` — a RESTRICTED expression: an identifier optionally followed by `.field`
     or `[index]` accessors (no operators/calls — bind a `let` for anything more). These lex as the ordinary
     IDENTIFIER / DOT / bracket / index-literal tokens so the parser reuses real expression nodes; `}` closes
     the hole and resumes string lexing (the next ISTR_CHUNK follows). Whitespace inside the hole is ignored. */
<IN_INTERP_HOLE>[ \t]+                          { yyextra->next_column_number += yyleng; }
<IN_INTERP_HOLE>{new_line}                      { ++(yyextra->next_line_number); yyextra->next_column_number = KAMA_LEXERINSTANCE_DEFAULT_COLUMN_ONE; }
  /* A hole holds names only — no declaration begins in one, no hand-off, no conversion — so every CONTEXTUAL word is
     a name here: `${slot}`, `${p.type}` (until `0.9.470` the hole refused all six). */
<IN_INTERP_HOLE>{identifier}                    { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); int t = getToken(yytext);
                                                  if (t == TYPE || t == SLOT || t == FILE_KW || t == GIVE || t == COPY || t == TRUNCATE || t == SPAWN || t == OUT || t == WHEN) t = IDENTIFIER;
                                                  if (t == IDENTIFIER) { RESERVED_CHECK(yytext); RECORD_IDENT(yytext, leng); } return t; }
<IN_INTERP_HOLE>{leading_zero_no_suffix}        { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); error("a leading 0 does not mean octal in kama — write 0o… for octal, or drop the 0", yyscanner); return DEC_LITERAL_NO_SUFFIX; }
<IN_INTERP_HOLE>{dec_literal_no_suffix}         { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return DEC_LITERAL_NO_SUFFIX; }
<IN_INTERP_HOLE>"."                             { RETURN_TOKEN(DOT, 1); }
<IN_INTERP_HOLE>"["                             { RETURN_TOKEN(LEFT_BRACKET, 1); }
<IN_INTERP_HOLE>"]"                             { RETURN_TOKEN(RIGHT_BRACKET, 1); }
  /* `${Mesh::extensions}`: a path is not a hole's name (SPEC, *Interpolation*), and without this rule the `:` below took
     the first colon of `::` for a format spec and named the second "an unexpected character in a format specifier"
     (KR-606). Longest match puts it ahead of `:`. It swallows the rest of the hole, so the `}` closes it as usual and the
     parser sees a plain `${Mesh}`: one mistake, one diagnostic, however many `::` or `:` follow. */
<IN_INTERP_HOLE>"::"[^}\n]*                     { yyextra->codeGenContext->line = yyextra->next_line_number;
                                                  yyextra->codeGenContext->col = yyextra->next_column_number;
                                                  yyextra->next_column_number += yyleng;
                                                  error("a string interpolation hole holds a value, a name with `.field` and `[index]` accessors, "
                                                        "and `::` names a type's or a module's member: bind it to a local first and interpolate "
                                                        "that, or join it with `+`", yyscanner); }
<IN_INTERP_HOLE>":"                             { yyextra->next_column_number += 1; BEGIN(IN_INTERP_SPEC); }   // a format spec follows the hole expr
<IN_INTERP_HOLE>"}"                             {
                                                 yyextra->next_column_number += 1;
                                                 yy_pop_state(yyscanner);                       // back to IN_REGULAR_STRING
                                                 yyextra->workString = std::make_shared<std::string>();   // accumulate the next chunk
                                               }
<IN_INTERP_HOLE>.                               { error("unexpected character in a string interpolation hole - only an identifier with member or index accessors is allowed", yyscanner); }
<IN_INTERP_HOLE><<EOF>>                         {
                                                  error("unexpected end of file in a string interpolation hole", yyscanner);
                                                  yyterminate();
                                               }

  /* Interpolation format spec `${expr:SPEC}` — the raw spec text (e.g. `.2`, `0x`, `0X`, `x`, `0o`, `0b`) is
     returned as ONE ISTR_SPEC token and parsed at codegen (kept raw so the AST/hole model is stable as the
     specifier vocabulary grows). The `}` closes the whole hole and resumes string lexing, exactly like the
     hole-state closer above. Entered from IN_INTERP_HOLE on `:` via BEGIN (no stack push — the IN_REGULAR_STRING
     pushed at `${` stays on the stack, so yy_pop_state here returns to it). */
<IN_INTERP_SPEC>[-+.0-9A-Za-z]+                 { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); return ISTR_SPEC; }
<IN_INTERP_SPEC>{new_line}                      { error("unexpected end of line in a string interpolation format specifier", yyscanner); }
<IN_INTERP_SPEC>"}"                             {
                                                 yyextra->next_column_number += 1;
                                                 yy_pop_state(yyscanner);                       // back to IN_REGULAR_STRING
                                                 yyextra->workString = std::make_shared<std::string>();   // accumulate the next chunk
                                               }
<IN_INTERP_SPEC>.                               { error("unexpected character in a string interpolation format specifier", yyscanner); }
<IN_INTERP_SPEC><<EOF>>                         {
                                                  error("unexpected end of file in a string interpolation format specifier", yyscanner);
                                                  yyterminate();
                                               }

  /* A tagged string `html"…"` / `sql"…"` / `stripIndent"…"` — an identifier IMMEDIATELY adjacent to a
     string's opening `"` (no whitespace). Trailing context `/\"` matches the identifier without consuming
     the quote, so the {regular_string_start} rule fires next and lexes the string/interpolation unchanged;
     the parser attaches this STRING_TAG to the resulting node. `foo "x"` (with a space) is NOT a tag. Placed
     before the plain {identifier} rule so it wins the same-length tie on quote-adjacency. */
{identifier}/\"                                 { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); RESERVED_CHECK(yytext); RECORD_IDENT(yytext, leng); return STRING_TAG; }
{identifier}                                   { int leng = yyleng; SAVE_TOKEN(yytext, leng, leng); if (yyextra && yyextra->taskAt == yytext) { yyextra->taskAt = nullptr; yyextra->taskLine = yyextra->codeGenContext->line; yyextra->taskWord = yytext; return *yytext == 'f' ? FIBER : JOB; } if (leng == 6 && std::strcmp(yytext, "shared") == 0 && sharedMarker(yyg->yy_hold_char, yyg->yy_c_buf_p)) return SHARED; int t = contextualWord(getToken(yytext), yyg->yy_hold_char, yyg->yy_c_buf_p, yyextra); if (t == IDENTIFIER) { RESERVED_CHECK(yytext); RECORD_IDENT(yytext, leng); } else if (t == COPY_NAME || t == GIVE_NAME || t == TRUNCATE_NAME || t == SPAWN_NAME || t == OUT_NAME || t == WHEN) RECORD_IDENT(yytext, leng); return t; }

","     { RETURN_TOKEN(COMMA, 1); }
"["     { RETURN_TOKEN(LEFT_BRACKET, 1); }
"]"     { RETURN_TOKEN(RIGHT_BRACKET, 1); }

"++"    { RETURN_TOKEN(PLUSPLUS, 2); }
"--"    { RETURN_TOKEN(MINUSMINUS, 2); }

"&&"    { RETURN_TOKEN(ANDAND, 2); }
"||"    { RETURN_TOKEN(OROR, 2); }

"=="    { RETURN_TOKEN(EQEQ, 2); }
"!="    { RETURN_TOKEN(NOTEQ, 2); }
"<="    { RETURN_TOKEN(LEQ, 2); }
">="    { RETURN_TOKEN(GEQ, 2); }

"*="    { RETURN_TOKEN(STAREQ, 2); }
"/="    { RETURN_TOKEN(DIVEQ, 2); }
"+="    { RETURN_TOKEN(PLUSEQ, 2); }
"-="    { RETURN_TOKEN(MINUSEQ, 2); }
"%="    { RETURN_TOKEN(MODEQ, 2); }

"<<"    { RETURN_TOKEN(LTLT, 2); }
">>"    { /* Inside a generic `<…>` (depth>0), `>>` closes two levels: hand back one `>` and return a
             single GT (the parser's GT-close action owns the decrement). Else it's the shift operator. */
          if (yyextra->genericDepth > 0) { yyless(1); RETURN_TOKEN(GT, 1); }
          else                           { RETURN_TOKEN(GTGT, 2); } }
">>="   { RETURN_TOKEN(GTGTEQ, 3); }
"<<="   { RETURN_TOKEN(LTLTEQ, 3); }
"&="    { RETURN_TOKEN(ANDEQ, 2); }
"|="    { RETURN_TOKEN(OREQ, 2); }
"^="    { RETURN_TOKEN(XOREQ, 2); }

"{"     { RETURN_TOKEN(LEFT_BRACE, 1); }
"}"     { RETURN_TOKEN(RIGHT_BRACE, 1); }
"@"     { if (yyextra && yyg->yy_hold_char == 'c' && strncmp(yyg->yy_c_buf_p + 1, "ompileFor", 9) == 0)   /* see yyreport_syntax_error */
              yyextra->gateLine = yyextra->next_line_number;
          RETURN_TOKEN(AT, 1); }
"#"     { RETURN_TOKEN(HASH, 1); }
"!"     { RETURN_TOKEN(EXCLAMATION, 1); }
"%"     { RETURN_TOKEN(PERCENT, 1); }
"&"     { RETURN_TOKEN(AMP, 1); }
"("     { RETURN_TOKEN(LPAREN, 1); }
")"     { RETURN_TOKEN(RPAREN, 1); }
"*"     { RETURN_TOKEN(STAR, 1); }
"+"     { RETURN_TOKEN(PLUS, 1); }
"->"    { yyextra->arrowLine = yyextra->next_line_number; yyless(1); RETURN_TOKEN(MINUS, 1); }   /* no such token: see yyreport_syntax_error */
"-"     { RETURN_TOKEN(MINUS, 1); }
"..."   { RETURN_TOKEN(ELLIPSIS, 3); }
"."     { if (yyextra) yyextra->dotEnd = yytext + 1; RETURN_TOKEN(DOT, 1); }   /* contextualWord: `p.spawn(…)` */
"/"     { RETURN_TOKEN(SLASH, 1); }
"::"    { RETURN_TOKEN(COLONCOLON, 2); }
":="    { RETURN_TOKEN(WALRUS, 2); }
":"     { RETURN_TOKEN(COLON, 1); }
";"     { RETURN_TOKEN(SEMICOLON, 1); }
"<"     { RETURN_TOKEN(LT, 1); }
"="     { RETURN_TOKEN(EQ, 1); }
">"     { RETURN_TOKEN(GT, 1); }
"?"     { RETURN_TOKEN(QUESTION, 1); }
"|"     { RETURN_TOKEN(BAR, 1); }
"~"     { RETURN_TOKEN(TILDE, 1); }
"^"     { RETURN_TOKEN(CARET, 1); }

.       {
              error("invalid token", yyscanner);
        }
%%

struct name_value {
  const char *name;
  int value;
};
static struct name_value keywords [] = { 
 /* This list must remain sorted!!! */
    {"abstract",    ABSTRACT},
    {"addr",        ADDR},
    {"alignof",     ALIGNOF},
    {"as",          AS},
    {"asm",         ASM},
    {"assert",      ASSERT},
    {"base",        BASE},
    {"bitcast",     BITCAST},
    {"bool",        BOOL},
    {"borrow",      BORROW},
    {"break",       BREAK},
    {"case",        CASE},
    {"cast",        CAST},
    {"cchar",       CCHAR},
    {"char",        CHAR},
    {"clong",       CLONG},
    {"comptime",    COMPTIME},
    {"const",       CONST},
    {"continue",    CONTINUE},
    {"copy",        COPY},
    {"copyElements", COPY_ELEMENTS},
    {"ctor",        CTOR},
    {"culong",      CULONG},
    {"debugAssert", DEBUG_ASSERT},
    {"default",     DEFAULT},
    {"do",          DO},
    {"drop",        DROP},
    {"else",        ELSE},
    {"enum",        ENUM},
    {"export",      EXPORT},
    {"expose",      EXPOSE},
    {"extends",     EXTENDS},
    {"extern",      EXTERN},
    {"false",       FALSE},
    /* CONTEXTUAL, like `slot`/`type`: it leads the file gate (`file @compileFor(FLAG);`) as a unit's
       first line, and names an ordinary binding everywhere else. The token is FILE_KW, not FILE,
       because <cstdio> defines FILE and bison writes the token name into an enum. */
    {"file",        FILE_KW},
    {"final",       FINAL},
    {"float32",     FLOAT32},
    {"float64",     FLOAT64},
    {"fn",          FN},
    {"fnptr",       FNPTR},
    {"for",         FOR},
    {"foreach",     FOREACH},
    {"friend",      FRIEND},
    {"give",        GIVE},
    {"hardware",    HARDWARE},
    {"if",          IF},
    {"immutable",   IMMUTABLE},
    {"implements",  IMPLEMENTS},
    {"import",      IMPORT},
    {"in",          IN},
    {"int16",       INT16},
    {"int32",       INT32},
    {"int64",       INT64},
    {"int8",        INT8},
    {"isize",       ISIZE},
    {"match",       MATCH},
    {"new",         NEW},
    {"null",        NULL_LITERAL},
    {"operator",    OPERATOR},
    {"out",         OUT},
    {"override",    OVERRIDE},
    {"panic",       PANIC},
    {"parallel_for", PARALLEL_FOR},
    {"parallel_spawn", PARALLEL_SPAWN},
    {"private",     PRIVATE},
    {"protected",   PROTECTED},
    {"public",      PUBLIC},
    {"ref",         REF},
    {"return",      RETURN},
    {"scope",       SCOPE},
    {"sizeof",      SIZEOF},
    {"slot",        SLOT},
    {"spawn",       SPAWN},
    {"static",      STATIC},
    {"string",      STRING},
    {"this",        THIS},
    {"true",        TRUE},
    {"truncate",    TRUNCATE},
    {"try",         TRY},
    {"type",        TYPE},
    {"uint16",      UINT16},
    {"uint32",      UINT32},
    {"uint64",      UINT64},
    {"uint8",       UINT8},
    {"unsafe",      UNSAFE},
    {"usize",       USIZE},
    {"virtual",     VIRTUAL},
    {"void",        VOID},
    {"when",        WHEN},
    {"while",       WHILE},
  };


/* Conduct a binary search for lexeme in the keywords array
 * between indices start (inclusive) and finish (exclusive)
 */
static int bin_search(const char *lexeme, int start, int finish)
{
  if (start >= finish)  /* Not found */
      return IDENTIFIER;
  else {
    int mid = (start+finish)/2;
    int cmp = strcmp(lexeme,keywords[mid].name);
    if (cmp == 0) 
      return keywords[mid].value;
    else if (cmp < 0)
      return bin_search(lexeme,start,mid);
    else
      return bin_search(lexeme,mid+1,finish);
  }
}

char getSimpleEscape(const char* input, int index)
{
  char rtn = 0;
  switch(input[index])
  {
    case '\'':
      rtn = '\'';
    break;
    case '"':
      rtn = '"';
    break;
    case '\\':
      rtn = '\\';
    break;
    case 0:
      rtn = 0;
    break;
    case 'a':
      rtn = '\a';
    break;
    case 'b':
      rtn = '\b';
    break;
    case 'f':
      rtn = '\f';
    break;
    case 'n':
      rtn = '\n';
    break;
    case 'r':
      rtn = '\r';
    break;
    case 't':
      rtn = '\t';
    break;
    case 'v':
      rtn = '\v';
    break;
    case '$':          // `\$` -> a literal `$` (so `\${` is a literal `${`, not an interpolation hole)
      rtn = '$';
    break;
  }

  return rtn;
}

/* Decode a single UTF-8 codepoint from `len` bytes (2–4). The bytes are well-formed: every text reaches
   the lexer through the driver's whole-file UTF-8 check (utf8Fault, KR-91), so an overlong, surrogate or
   out-of-range form was refused before this runs, and the flex pattern fixes `len` to the lead byte's. */
unsigned decodeUTF8Codepoint(const char* bytes, int len)
{
  const unsigned char* b = (const unsigned char*)bytes;
  unsigned cp = b[0] & (0x7Fu >> len);
  for (int i = 1; i < len; ++i) cp = (cp << 6) | (unsigned)(b[i] & 0x3F);
  return cp;
}

/* `copy`, `give`, `out` and `truncate` name a binding, as `type`, `slot` and `file` do, and are keywords only where
   their grep anchor stands (SPEC § kama's keywords): `give`/`copy`/`out` directly before a NAME — a hand-off's
   operand is a named value, and so is the place an `out` argument fills; an `out` parameter's type is a name too —
   other than `in` (a `foreach` binding so named), or before a literal, which the checker then refuses as no named
   value; `truncate` before `<`, a name and `>`. Anywhere else the word is its NAME token, which the grammar admits
   exactly where it admits `slot` — so the four name no type, free function or enum member either. (`out` joined in
   `0.9.1015`, KR-430: every use of the modifier in the corpus was already `out` before a name.)

   The decision needs the text after the word, and the whole source is one flex buffer: `hold` is the character flex
   swapped a NUL over at the match's end, and `after` points at that NUL, so the text continues at after[1]. Blanks
   and comments are skipped, as the parser skips them. */
/* `spawn` (KR-337) is the keyword where a spawn can start: before a name (`spawn f(…)`, `spawn fiber …`, `spawn job …`) or before its
   one clause (`spawn(stack: …) f(…)`). Anywhere else, and always directly after a `.`, it is SPAWN_NAME, so a method
   is free to be called `spawn`, as engines name creating an entity (Bevy's `commands.spawn`). The one spelling that
   cannot be a name is a call of a `spawn` with `stack:` as its first label, which reads as the clause. */
/* `shared` (KR-395) is a method's receiver marker only directly before `fn` or `const fn`, and a name everywhere else,
   as std's tar reader uses it for a field. `hold` and `after` are contextualWord's. */
static bool sharedMarker(char hold, const char* after)
{
  size_t k = 0;
  auto at = [&](size_t j) -> char { return j == 0 ? hold : after[j]; };
  auto blank = [&]() {
    for (;;) {
      const char c = at(k);
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++k; continue; }
      if (c == '/' && at(k + 1) == '/') { while (at(k) && at(k) != '\n') ++k; continue; }
      if (c == '/' && at(k + 1) == '*') { k += 2; while (at(k) && !(at(k) == '*' && at(k + 1) == '/')) ++k; if (at(k)) k += 2; continue; }
      return;
    }
  };
  /* A word starts past a blank or a comment, so `k` is never 0 here and `after + k` is the text itself. */
  auto word = [&](const char* w, size_t n) {
    if (k == 0 || std::strncmp(after + k, w, n) != 0 || std::isalnum((unsigned char)after[k + n]) || after[k + n] == '_') return false;
    k += n;
    return true;
  };
  blank();
  if (word("fn", 2)) return true;
  if (!word("const", 5)) return false;
  blank();
  return word("fn", 2);
}

static int contextualWord(int t, char hold, const char* after, struct LexerInstanceData* data)
{
  if (t == SPAWN && data) {
    size_t k = 0;
    auto at = [&](size_t j) -> char { return j == 0 ? hold : after[j]; };
    auto blank = [&]() {
      for (;;) {
        const char c = at(k);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++k; continue; }
        if (c == '/' && at(k + 1) == '/') { while (at(k) && at(k) != '\n') ++k; continue; }
        if (c == '/' && at(k + 1) == '*') { k += 2; while (at(k) && !(at(k) == '*' && at(k + 1) == '/')) ++k; if (at(k)) k += 2; continue; }
        return;
      }
    };
    if (const char* p = data->dotEnd) {   /* the text between the last `.` and this word, the word being 5 bytes */
      const char* word = after - 5;
      while (p < word && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
      if (p == word) return SPAWN_NAME;
    }
    blank();
    const char c = at(k);
    if (std::isalpha((unsigned char)c) || c == '_') {
      auto word = [&](const char* w, size_t n) { return std::strncmp(after + k, w, n) == 0 && !(std::isalnum((unsigned char)after[k + n]) || after[k + n] == '_'); };
      if (k > 0 && (word("fiber", 5) || word("job", 3)))
        data->taskAt = after + k;   /* `spawn fiber …`, `spawn job …`: the identifier rule returns FIBER or JOB at exactly that byte */
      return t;
    }
    if (c != '(') return SPAWN_NAME;
    ++k; blank();
    if (std::strncmp(after + k, "stack", 5) != 0 || std::isalnum((unsigned char)after[k + 5]) || after[k + 5] == '_') return SPAWN_NAME;
    k += 5; blank();
    return at(k) == ':' ? t : SPAWN_NAME;
  }
  if (t != GIVE && t != COPY && t != OUT && t != TRUNCATE) return t;
  const int name = t == GIVE ? GIVE_NAME : t == COPY ? COPY_NAME : t == OUT ? OUT_NAME : TRUNCATE_NAME;
  const char* word = t == GIVE ? "give" : t == COPY ? "copy" : t == OUT ? "out" : "truncate";
  /* Directly after a `.` the word is a member's name, whatever follows: `borrow r.copy as v` puts it before the name
     `as`, which the lookahead below would read as a hand-off (KR-431). */
  if (data && data->dotEnd) {
    const char* p = data->dotEnd;
    const char* at0 = after - std::strlen(word);
    while (p < at0 && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
    if (p == at0) return name;
  }
  size_t i = 0;
  auto at = [&](size_t k) -> char { return k == 0 ? hold : after[k]; };
  auto identStart = [](char c) { return std::isalpha((unsigned char)c) || c == '_'; };
  auto identChar = [](char c) { return std::isalnum((unsigned char)c) || c == '_'; };
  auto blank = [&]() {
    for (;;) {
      const char c = at(i);
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
      if (c == '/' && at(i + 1) == '/') { while (at(i) && at(i) != '\n') ++i; continue; }
      if (c == '/' && at(i + 1) == '*') {
        i += 2;
        while (at(i) && !(at(i) == '*' && at(i + 1) == '/')) ++i;
        if (at(i)) i += 2;
        continue;
      }
      return;
    }
  };
  blank();
  if (at(i) == '(' && data) { data->parenWord = word; data->parenWordLine = data->codeGenContext->line; }   /* see yyreport_syntax_error */
  if (t == TRUNCATE) {
    if (at(i) != '<') return name;
    ++i; blank();
    if (!identStart(at(i))) return name;
    while (identChar(at(i))) ++i;
    blank();
    return at(i) == '>' ? t : name;
  }
  const char c = at(i);
  if (c == '"' || std::isdigit((unsigned char)c)) return t;
  if (!identStart(c)) return name;
  if (c == 'i' && at(i + 1) == 'n' && !identChar(at(i + 2))) return name;
  return t;
}

static int getToken(const char *lexeme)
{

  static int num_keywords = sizeof(keywords) / sizeof(name_value);
  int token = bin_search(lexeme,0,num_keywords);
  if (token == -1)
    token = IDENTIFIER;
  return token;
}

/* ---- C's reserved words, which kama reserves too (SPEC.md § Modules) ------------------
 *
 * kama lowers to C, and a kama name that is a C keyword emits C that does not compile: `int32 switch;`
 * becomes `int32_t switch;`. Measured at `0.9.80`, the exposure was not one position but seven — struct
 * field, variant payload field, variant case union member, vtable slot, parameter (in the prototype, the
 * definition AND the thunk cast), local, and an `expose`d function's bare C name. Type names, function
 * names and enum case constants are scope-prefixed and were never at risk.
 *
 * The alternative was to RENAME on collision (`switch` -> `k_switch`) and keep the spelling legal.
 *
 * ⚠️ KR-67 has since made that rename REAL, for a different reason: every name kama owns now reaches C as
 * `k_<name>`, so no header macro can rewrite it (SPEC § C names). All three sub-problems the rename used to
 * carry are therefore gone — a user's own `k_switch` becomes `k_k_switch` and cannot clash, the declared C
 * surface (`expose`/`extern`) is exactly the exempt set, and the C name never reaches a diagnostic, a hover
 * or a `kama query` answer because those are keyed by the AST.
 *
 * The reservation is kept ANYWAY, and the reasons are now these: reserving a spelling and relaxing it later
 * is source-compatible while the reverse is not (pre-1.0 is the only moment to choose); one lexer rule
 * covering every position is simpler than a rule with a prefixed/unprefixed split; nobody needs a local
 * called `switch`; and the DECLARED C SURFACE still requires it — an `extern fn` or `expose` name is not
 * prefixed, so a C keyword there would reach the C compiler verbatim.
 *
 * Corpus cost, measured before deciding by PRINTING every match rather than counting it: zero. Every hit
 * across lib/ tests/ prelude/ examples/ bench/ is a comment.
 *
 * The table is the FULL C11 + C23 set, not just the 38 spellings kama leaves free. The other 21 are
 * already kama keywords and so never reach the identifier rule — but kama's own reserved list may shrink
 * later, and a wider table costs nothing since an entry only ever fires on a real collision.
 *
 * This list must remain sorted (bin_search), and `tools/check-c-keywords.sh` holds it to both standards.
 */
static const char* c_reserved[] = {
    "_Alignas", "_Alignof", "_Atomic", "_BitInt", "_Bool", "_Complex", "_Decimal128", "_Decimal32",
    "_Decimal64", "_Generic", "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local",
    "alignas", "alignof", "auto", "bool", "break", "case", "char", "const", "constexpr", "continue",
    "default", "do", "double", "else", "enum", "extern", "false", "float", "for", "goto", "if",
    "inline", "int", "long", "nullptr", "register", "restrict", "return", "short", "signed", "sizeof",
    "static", "static_assert", "struct", "switch", "thread_local", "true", "typedef", "typeof",
    "typeof_unqual", "union", "unsigned", "void", "volatile", "while",
};

/* Is this spelling reserved by C, and therefore by kama? Declared in kama.forward.h. Lives here beside
   `kamaIsKeyword` for the same single-source-of-truth reason: one table per language, in the lexer. */
bool cIsReservedWord(const char *word)
{
  int lo = 0, hi = (int)(sizeof(c_reserved) / sizeof(c_reserved[0]));
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    int cmp = strcmp(word, c_reserved[mid]);
    if (cmp == 0) return true;
    if (cmp < 0) hi = mid; else lo = mid + 1;
  }
  return false;
}


/* The diagnostic for a reserved spelling, reported once per file per spelling (see RESERVED_CHECK).
 *
 * Four of these already had a BETTER message than "reserved", and losing it would be a regression the
 * corpus would not have caught: `int`, `double` and `float` are retired TYPE spellings that a C or Java
 * reader will try, and telling them the width to write is the whole point. Those arms used to live in
 * `checkTypeResolves`, which the lexer now precedes — so the guidance moves here rather than dying.
 * (`uint` is NOT a C keyword and so is not reserved; it stays on the type-position path, which is the one
 * asymmetry here and is asserted in tools/check-c-keywords.sh so nobody "fixes" it by accident.) */
static std::string cReservedWhy(const std::string& w)
{
  if (w == "int")
    return "`int` is a reserved word — write `int32` for a fixed 32-bit integer, or `isize` for a "
           "platform-width size (the type of a length or index)";
  if (w == "long")
    return "`long` is a reserved word — write `clong` (or `culong`) for C's `long` in an `extern` signature, "
           "`int64` for a fixed 64-bit integer, or `isize` for a platform-width size";
  if (w == "double" || w == "float")
    return "`" + w + "` is a reserved word — every kama float states its width: write `float64`"
         + (w == "float" ? " or `float32`" : " (`double` was an alias for it)");
  return "`" + w + "` is a reserved word — kama reserves every C keyword, because it lowers to C and a "
         "name that collides with one emits C that does not compile. Pick another name";
}

// Does this spelling lex as a reserved word rather than an identifier? The LSP's rename validation asks
// here rather than carrying its own keyword list, so the two can never drift (the table above is the
// single source of truth — tools/check-syntax-drift.sh already holds the VS Code grammar to it).
// NB: bin_search returns IDENTIFIER (not -1) on a miss, which is what `getToken` above actually relies on.
bool kamaIsKeyword(const char *word)
{
  return bin_search(word, 0, (int)kamaKeywordCount()) != IDENTIFIER;
}

/* Would this spelling lex as an identifier? A LEXICAL question, so it lives here beside kamaIsKeyword
   rather than in whichever caller happened to need it first. Two do: the LSP's rename validation (an
   editor will happily send `2x`, `my var` or `return` as a new name, and writing any of those produces a
   file that no longer parses) and the manifest reader, where a `modules` key or a `name` override becomes
   a segment of a module's name and so has to be spellable in an `import`. */
bool kamaIsIdentifier(const std::string &s)
{
  if (s.empty()) return false;
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
  for (char ch : s)
    if (!(isalnum((unsigned char)ch) || ch == '_')) return false;
  return !kamaIsKeyword(s.c_str());
}

/* The keyword table, exposed for keyword COMPLETION (LSP M4.3). Same single-source-of-truth reasoning as
   kamaIsKeyword: the completion list and the lexer must never disagree about what a keyword is. */
size_t kamaKeywordCount(void)
{
  return sizeof(keywords) / sizeof(name_value);
}

const char *kamaKeywordAt(size_t i)
{
  return i < kamaKeywordCount() ? keywords[i].name : "";
}

/* A `\u{…}` escape names one Unicode scalar value: never a surrogate (U+D800–U+DFFF, which UTF-8 cannot
   encode alone) and never above U+10FFFF. Such an escape used to be DELETED from a string without a word, and
   accepted as a `char` (KR-91). The error points at the escape itself; the position the enclosing token will
   carry is put back afterwards. */
bool scalarEscape(unsigned cp, int column, yyscan_t scanner)
{
    const char* why = cp > 0x10FFFF ? "is above U+10FFFF, the last Unicode scalar value"
                    : (cp >= 0xD800 && cp <= 0xDFFF) ? "names a surrogate (U+D800-U+DFFF), which is not a Unicode scalar value"
                    : nullptr;
    if (!why) return true;
    LexerInstanceData* data = yyget_extra(scanner);
    int savedLine = data->codeGenContext->line, savedCol = data->codeGenContext->col;
    data->codeGenContext->line = data->next_line_number;
    data->codeGenContext->col  = column;
    error((std::string("a `\\u{...}` escape ") + why).c_str(), scanner);
    data->codeGenContext->line = savedLine;
    data->codeGenContext->col  = savedCol;
    return false;
}

/* One Unicode scalar value (scalarEscape refused anything else) as its UTF-8 bytes. U+0000 is one NUL byte:
   it used to come back EMPTY, because the result was built from a C string. */
std::string hexToUTF8(unsigned cp)
{
    std::string s;
    if (cp < 0x80)         s += (char)cp;
    else if (cp < 0x800)   s += (char)(0xC0 | (cp >> 6));
    else if (cp < 0x10000) { s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 63)); }
    else                   { s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 63));
                             s += (char)(0x80 | ((cp >> 6) & 63)); }
    if (cp >= 0x80) s += (char)(0x80 | (cp & 63));
    return s;
}

void error(const char *msg, yyscan_t scanner)
{
    LexerInstanceData* data = yyget_extra(scanner);
    std::string msgString(msg);
    std::string tokenString(" [");
    tokenString.append(yyget_text( scanner ));
    tokenString.append("]");
    data->codeGenContext->handleError(data->codeGenContext->line, data->codeGenContext->col, "Lexical", msgString.append( tokenString ) );
}
