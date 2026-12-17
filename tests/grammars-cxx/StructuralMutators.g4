/*
 * Copyright (c) 2026 Renata Hodovan, Akos Kiss.
 *
 * Licensed under the BSD 3-Clause License
 * <LICENSE.rst or https://opensource.org/licenses/BSD-3-Clause>.
 * This file may not be copied, modified, or distributed except
 * according to those terms.
 */


/*
 * This test checks whether the mutators that restructure nested rules,
 * quantifiers and names produce syntactically valid tests. The population is
 * built from a seed with nested loops, nested tags and repeated names, and
 * every mutator is run alone on it.
 */

// TEST-PROCESS-CXX: {grammar}.g4 -o {tmpdir}
// TEST-BUILD-CXX: --generator={grammar}Generator --serializer=grammarinator::runtime::SimpleSpaceSerializer --includedir={tmpdir} --builddir={tmpdir}/build
// TEST-PARSE: -g {grammar}.g4 -j 1 -r start --hidden WS -o {tmpdir}/population/ --tree-format json {grammar}.txt
// TEST-GENERATE-CXX: {tmpdir}/build/bin/grammarinator-generate-{grammar_lower} -r start -n 5 --population {tmpdir}/population/ --tree-format json --allowlist interchange_rule -o {tmpdir}/{grammar}_interchange_rule%d.txt
// TEST-GENERATE-CXX: {tmpdir}/build/bin/grammarinator-generate-{grammar_lower} -r start -n 5 --population {tmpdir}/population/ --tree-format json --allowlist copy_header -o {tmpdir}/{grammar}_copy_header%d.txt
// TEST-GENERATE-CXX: {tmpdir}/build/bin/grammarinator-generate-{grammar_lower} -r start -n 5 --population {tmpdir}/population/ --tree-format json --allowlist lift_item -o {tmpdir}/{grammar}_lift_item%d.txt
// TEST-GENERATE-CXX: {tmpdir}/build/bin/grammarinator-generate-{grammar_lower} -r start -n 5 --population {tmpdir}/population/ --tree-format json --allowlist sink_item -o {tmpdir}/{grammar}_sink_item%d.txt
// TEST-GENERATE-CXX: {tmpdir}/build/bin/grammarinator-generate-{grammar_lower} -r start -n 5 --population {tmpdir}/population/ --tree-format json --allowlist split_names -o {tmpdir}/{grammar}_split_names%d.txt
// TEST-ANTLR: {grammar}.g4 -o {tmpdir}
// TEST-REPARSE: -p {grammar}Parser -l {grammar}Lexer -r start {tmpdir}/{grammar}_interchange_rule%d.txt
// TEST-REPARSE: -p {grammar}Parser -l {grammar}Lexer -r start {tmpdir}/{grammar}_copy_header%d.txt
// TEST-REPARSE: -p {grammar}Parser -l {grammar}Lexer -r start {tmpdir}/{grammar}_lift_item%d.txt
// TEST-REPARSE: -p {grammar}Parser -l {grammar}Lexer -r start {tmpdir}/{grammar}_sink_item%d.txt
// TEST-REPARSE: -p {grammar}Parser -l {grammar}Lexer -r start {tmpdir}/{grammar}_split_names%d.txt

grammar StructuralMutators;

start : stmt* ;

stmt
  : 'for' '(' ID '<' ID ')' '{' stmt* '}'
  | '<' ID '>' stmt* '</' ID '>'
  | ID '=' ID ';'
  ;

ID : [a-z]+ ;
WS : [ \t\r\n]+ -> skip ;
