#include <check.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/types.h>
#include <talloc.h>
#include <unistd.h>
#include "lua.h" // fixme, shouldn;t need this
#include "galvinise.h"

static lua_State *galv;
int galv_stack_dump(lua_State *, const char *msg);

static void setup_galv(void) {
	galv = galvinise_init(NULL, NULL);
	lua_newtable(galv);
}

static void release_galv(void) {
}

static char **golden_files;

static void
push_string(lua_State *L, const char *key, const char *value) {
	lua_pushstring(L, key);
	lua_pushstring(L, value);
	lua_settable(L, -3);
}

START_TEST(test_galv_create) {
	lua_State *L = galvinise_init(NULL, NULL);
	ck_assert_ptr_ne(L, NULL);
} END_TEST

START_TEST(test_galv_env_get) {
	lua_State *L = galvinise_init(NULL, NULL);
	lua_State *L2 = galvinise_environment_get();
	ck_assert_ptr_eq(L, L2);
} END_TEST

START_TEST(test_galv_simple_string) {
	char *out = galvinise_buf("Hello", 5);
	ck_assert_str_eq("Hello", out);
} END_TEST

START_TEST(test_galv_long_string) {
	const char *str =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
		"abcdefghijklmnopqrstuvwxyz"
		"function() { some js; }"
		"if (x > y) { x = y; y = x }";
	char *out = galvinise_buf(str, strlen(str));
	ck_assert_str_eq(str, out);
} END_TEST

START_TEST(test_galv_var) {
	const char *str = "$FOO";
	push_string(galv, "FOO", "Elvis");
	char *out = galvinise_buf(str, strlen(str));
	ck_assert_str_eq("Elvis", out);
} END_TEST

START_TEST(test_galv_many_var) {
	const char *str = "$FOO $BAR $FOO $BAZ";
	push_string(galv, "FOO", "Elvis");
	push_string(galv, "BAR", "Is");
	push_string(galv, "BAZ", "The King");
	char *out = galvinise_buf(str, strlen(str));
	ck_assert_str_eq("Elvis Is Elvis The King", out);
} END_TEST

START_TEST(test_galv_dollar_dollar) {
	char *out = galvinise_buf("$$", 2);
	ck_assert_str_eq("$", out);
} END_TEST

START_TEST(test_galv_function) {
	char *str = "{{ function x() return 'hello world'; end}}$x()";
	char *out = galvinise_buf(str, strlen(str));
	ck_assert_str_eq("hello world", out);
} END_TEST

/* "}}" inside Lua strings, tables and comments does not end a block. */
START_TEST(test_galv_block_nested_braces) {
	char *out = galvinise_buf("{{ t = {a = {b = 1}} }}$t.a.b", 0);
	ck_assert_str_eq("1", out);
} END_TEST

START_TEST(test_galv_block_tight_close) {
	char *out = galvinise_buf("{{ return #{1,2}}}|", 0);
	ck_assert_str_eq("2|", out);
} END_TEST

START_TEST(test_galv_block_strings) {
	char *out = galvinise_buf(
			"{{ return \"a}}\" .. 'b}}\\'' .. [==[c]]}}]==] }}|", 0);
	ck_assert_str_eq("a}}b}}'c]]}}|", out);
} END_TEST

START_TEST(test_galv_block_comments) {
	char *out = galvinise_buf(
			"{{ --[[ }} ]] x = 7 -- set x }}$x|", 0);
	ck_assert_str_eq("7|", out);
} END_TEST

START_TEST(test_galv_symbol_punctuation) {
	char *out = galvinise_buf(
			"{{ t = {7} n = 3 }}[$n] $n: $n. $t[1]", 0);
	ck_assert_str_eq("[3] 3: 3. 7", out);
} END_TEST

START_TEST(test_galv_builtins) {

} END_TEST

/* Errors in template Lua exit(1) with a message; they must not crash. */
START_TEST(test_galv_runtime_error) {
	galvinise_buf("a\n{{ error('boom') }}", 0);
} END_TEST

START_TEST(test_galv_syntax_error) {
	galvinise_buf("a\n{{ local = }}", 0);
} END_TEST

START_TEST(test_galv_inline_error) {
	galvinise_buf("a $nosuch(1) b", 0);
} END_TEST

START_TEST(test_galv_unterminated_block) {
	galvinise_buf("a\n{{ return 1 }", 0);
} END_TEST

START_TEST(test_galv_undefined_symbol) {
	galvinise_buf("a $INVALID b", 0);
} END_TEST

START_TEST(test_galv_undefined_nested_symbol) {
	// Used to abort with a Lua PANIC (unprotected index of nil).
	galvinise_buf("a $nope.field b", 0);
} END_TEST

START_TEST(test_galv_index_number_symbol) {
	galvinise_buf("{{ n = 5 }}$n.x", 0);
} END_TEST

START_TEST(test_galv_unterminated_string) {
	galvinise_buf("{{ return \"x }}", 0);
} END_TEST

START_TEST(test_galv_unbalanced_brace) {
	galvinise_buf("{{ t = { }} more", 0);
} END_TEST

START_TEST(test_galv_unterminated_comment) {
	char *out = galvinise_buf("a{-{ b }", 0);
	ck_assert_str_eq("a", out);
} END_TEST

/* Read back what was written to the dependency file, and stop listing. */
static char *
deps_get(void) {
	static char buf[200];
	size_t n;

	rewind(galvinise_deps);
	n = fread(buf, 1, sizeof(buf) - 1, galvinise_deps);
	buf[n] = 0;
	fclose(galvinise_deps);
	galvinise_deps = NULL;
	return buf;
}

// The input and everything it includes are listed; with no outfile,
// nothing is written.
START_TEST(test_galv_deps_include) {
	struct galv_file job = { NULL, "test005.gvz", NULL };

	ck_assert_int_eq(chdir("../tests"), 0);
	galvinise_deps = tmpfile();
	galvinise(&job);
	ck_assert_str_eq(" test005.gvz test004.gvz", deps_get());
} END_TEST

// includeraw files are listed, and output is still produced.
START_TEST(test_galv_deps_includeraw) {
	char *out;

	ck_assert_int_eq(chdir("../tests"), 0);
	galvinise_deps = tmpfile();
	out = galvinise_buf("a{{ includeraw 'test014.include' }}b", 0);
	ck_assert_str_eq(" test014.include", deps_get());
	ck_assert_str_eq("aInclude value of foo is: $foo\nb", out);
} END_TEST

// Modules loaded with require are listed, each time they are required
// (even if already loaded); built in modules are not.
START_TEST(test_galv_deps_require) {
	char *out;

	ck_assert_int_eq(chdir("../tests"), 0);
	galvinise_deps = tmpfile();
	out = galvinise_buf("{{ return require('test024').greeting }}"
			"{{ require 'string' }}{{ require 'test024' }}", 0);
	ck_assert_str_eq(" ./test024.lua ./test024.lua", deps_get());
	ck_assert_str_eq("Hello from a module", out);
} END_TEST

// Without galvinise_deps set nothing is listed (and nothing crashes).
START_TEST(test_galv_deps_off) {
	struct galv_file job = { NULL, "test005.gvz", NULL };

	ck_assert_int_eq(chdir("../tests"), 0);
	ck_assert_ptr_eq(galvinise_deps, NULL);
	galvinise(&job);
} END_TEST

START_TEST(test_galv_golden) {
	struct galv_file *job;
	const char *p, *q;
	char buf[100]; // fixme size
	int rv;

	job = talloc_zero(NULL, struct galv_file);

	// Should be idempotent even on non-forks
	if (chdir("../tests") != 0) {
		perror("chdir");
		ck_abort();
	}

	p = golden_files[_i];
	q = strstr(p, ".gvz");
	snprintf(buf, 100, "diff -u tmp %.*s.expect", (int)(q - p), p);
	job->name = p;
	job->next = NULL;
	job->outfile = "tmp";
	galvinise(job);
	rv = system(buf);
	ck_assert_int_eq(rv, 0);
} END_TEST

Suite *galv_suite(void *ctx) {
	Suite *s;

	s = suite_create("Galv");
	
	{
		TCase *tc;
		
		tc = tcase_create("Init");
		suite_add_tcase(s, tc);

		tcase_add_test(tc, test_galv_create);
		tcase_add_test(tc, test_galv_env_get);
		// FIXME: Tests testing command line args
	}
	{
		TCase *tc;
		
		tc = tcase_create("Buf");
		suite_add_tcase(s, tc);
		tcase_add_checked_fixture(tc, setup_galv, release_galv);

		tcase_add_test(tc, test_galv_simple_string);
		tcase_add_test(tc, test_galv_long_string);
		tcase_add_test(tc, test_galv_var);
		tcase_add_test(tc, test_galv_many_var);
		tcase_add_test(tc, test_galv_dollar_dollar);
		tcase_add_test(tc, test_galv_function);
		tcase_add_test(tc, test_galv_builtins);
		tcase_add_test(tc, test_galv_block_nested_braces);
		tcase_add_test(tc, test_galv_block_tight_close);
		tcase_add_test(tc, test_galv_block_strings);
		tcase_add_test(tc, test_galv_block_comments);
		tcase_add_test(tc, test_galv_symbol_punctuation);
	}
	{
		TCase *tc;

		tc = tcase_create("Errors");
		suite_add_tcase(s, tc);
		tcase_add_checked_fixture(tc, setup_galv, release_galv);

		tcase_add_exit_test(tc, test_galv_runtime_error, 1);
		tcase_add_exit_test(tc, test_galv_syntax_error, 1);
		tcase_add_exit_test(tc, test_galv_inline_error, 1);
		tcase_add_exit_test(tc, test_galv_unterminated_block, 1);
		tcase_add_exit_test(tc, test_galv_undefined_symbol, 1);
		tcase_add_exit_test(tc, test_galv_undefined_nested_symbol, 1);
		tcase_add_exit_test(tc, test_galv_index_number_symbol, 1);
		tcase_add_exit_test(tc, test_galv_unterminated_string, 1);
		tcase_add_exit_test(tc, test_galv_unbalanced_brace, 1);
		tcase_add_test(tc, test_galv_unterminated_comment);
	}
	{
		TCase *tc;

		tc = tcase_create("Deps");
		suite_add_tcase(s, tc);
		tcase_add_checked_fixture(tc, setup_galv, release_galv);

		tcase_add_test(tc, test_galv_deps_include);
		tcase_add_test(tc, test_galv_deps_includeraw);
		tcase_add_test(tc, test_galv_deps_require);
		tcase_add_test(tc, test_galv_deps_off);
	}
	{
		TCase *tc;
		DIR *dir;
		struct dirent *dirent;
		int i = 0;
		int max_golden = 10; // starting guess
		golden_files = talloc_array(ctx, char *, max_golden);

		tc = tcase_create("Golden");
		suite_add_tcase(s, tc);
		tcase_add_checked_fixture(tc, setup_galv, release_galv);

		dir = opendir("../tests/");
		while ((dirent = readdir(dir))) {
			char *p;
			p = dirent->d_name;
			if (strncmp(p, "test", 4) != 0) continue;
			p += 4;
			if (!isdigit(*p ++) || !isdigit(*p ++) || !isdigit(*p ++)) continue;
			if (strcmp(p, ".gvz") != 0) continue;
			p = dirent->d_name;
			// FIXME: Leak
			if (i >= max_golden) {
				max_golden *= 2;
				golden_files = talloc_realloc(ctx, golden_files, char *, max_golden);
			}
			golden_files[i ++] = talloc_strdup(golden_files, p);
		}
		tcase_add_loop_test(tc, test_galv_golden, 0, i);
	}
	return s;
}


