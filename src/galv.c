#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <talloc.h>
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>

#include "galv.h"
#include "galvinise.h"
// FIXME: This should be in modules.h or similar
#include "modules/css/colours.h"
#include "diskslurp.h"

int DEBUG_LEVEL = 1;

// Lua environment 
static int gref;

static struct predef_symbols {
	const char *symbol;
	const char *value;
} predef_symbols[] = {
	{ "GALVINISE", "Galvinise 0.1" },
	{ "GALVINISE_VERSION", "0.1" },
	{ "PANTS", "On" },
	{ "$", "$" },
};
#define N_PREDEF_SYMS ((int)(sizeof(predef_symbols)/sizeof(predef_symbols[0])))

static int galv_lua_include(lua_State *L);
static int galv_lua_includeraw(lua_State *L);
static int galv_lua_require(lua_State *L);
static int galv_lua_outraw(lua_State *L);

static int process_file(struct blam *, const char *infilename);
static int process_internal(const char *name, const char *in, int len,
		struct blam *out);

/**
 * The template currently being processed.  Sources form a stack so that an
 * error in an included file can report where it was included from.
 */
struct galv_source {
	struct galv_source *prev;
	const char *name;
	const char *start;
	const char *end;
	const char *at;	// Where we are in this file (for the include chain)
	// Cache for source_line(), as blocks are evaluated in order.
	const char *scan_pos;
	int scan_line;
};
static struct galv_source *cur_source = NULL;

static int source_line(struct galv_source *src, const char *pos);
static void report_context(struct galv_source *src, int line, int errline);
static void report_error(struct galv_source *src, const char *at, int errline,
		const char *fmt, ...) __attribute__((format(printf, 4, 5)));

static int extract_symbol(const char *start, bool *iscall);
static int eval_symbol(struct blam *blam, const char *sym, int len);
static int eval_inline(struct blam *blam, const char *sym, int len);
static int eval_lua(struct blam *blam, const char *sym, int len,
		const char *at);
static int eval_chunk(const char *prefix, const char *code, int len,
		const char *at, int nresults);
static int init_symbols(void);
static int walk_symbol(const char *sym, int len, const char *at);
static const char *slurp_comment(const char *p, const char *end);
static const char *find_block_end(const char *p, const char *end,
		const char **bad, const char **what);
static int write_object(struct blam *blam, lua_State *L, int index);

void galv_stack_dump(lua_State *lua,const char *msg,...);


static const luaL_Reg methods[] = {
	{ "include",	galv_lua_include },
	{ "includeraw", galv_lua_includeraw },
	{ "Oraw",	galv_lua_outraw },
	{ NULL, NULL },
};

lua_State *L = NULL;
FILE *galvinise_deps = NULL;

lua_State *
galvinise_init(int *argc, char **argv) {
	L = luaL_newstate();
	assert(L);
	luaL_openlibs(L);
	init_symbols();

	colours_init(L);

	return L;
}

/**
 * Get the Lua environment galvinise uses.
 *
 * You can pass your own values to the template from here.
 * Any symbol starting with galv or blam is reserved.
 */
lua_State *galvinise_environment_get(void) {
	return L;
}

int galvinise_set_value_str(lua_State *L, const char *str) {
	char *end;
	char *tmp;

	end = strchr(str, '=');
	if (!end) {
		printf("No '=' in arg: %s\n", str);
		return -1;
	}
	lua_pushstring(L, str);

	// FIXME: use generic allocator
	tmp = strndup(str, end-str -1);
	lua_setglobal(L, tmp);
	free(tmp);
	return 0;
}

/**
 * Initialise the predefined symbols.  At the moment we have the galvanise ones
 * only.
 */
static int
init_symbols(void) {
	int i;

	assert(L);
	if (!L) return -1;

	for (i = 0 ; i < N_PREDEF_SYMS ; i ++) {
		lua_pushstring(L, predef_symbols[i].value);
		lua_setglobal(L, predef_symbols[i].symbol);
	}

	for (i = 0 ; methods[i].name ; i ++) {
		lua_pushcfunction(L, methods[i].func);
		lua_setglobal(L, methods[i].name);
	}

	// Wrap require, so the files it loads are listed as dependencies
	lua_getglobal(L, "require");
	lua_pushcclosure(L, galv_lua_require, 1);
	lua_setglobal(L, "require");

	return 0;
}

int
galvinise(struct galv_file *inputfile) {
	struct blam *blam;
	int rv;

	if (lua_gettop(L) < 1 || !lua_istable(L, -1)) {
		lua_newtable(L);
	}

	// Set the metatable __index field to be the _G table
	// FIXME: I could reuse this table for speed/memory
	lua_newtable(L);
	lua_getglobal(L, "_G");
	lua_setfield(L, -2, "__index");
	lua_setmetatable(L,  -2);
	gref = luaL_ref(L, LUA_REGISTRYINDEX);

	// Check the input first, so a missing one leaves no empty output
	if (access(inputfile->name, R_OK) != 0) {
		fprintf(stderr, "Unable to open '%s': %s\n",
				inputfile->name, strerror(errno));
		luaL_unref(L, LUA_REGISTRYINDEX, gref);
		return -1;
	}

	if (inputfile->outfile)
		blam = blam_init(inputfile, inputfile->outfile);
	else
		blam = blam_null_init(inputfile);
	if (!blam) {
		luaL_unref(L, LUA_REGISTRYINDEX, gref);
		return -1;
	}
	// FIXME: Should be in the registry
	lua_pushlightuserdata(L, blam);
	lua_setglobal(L, "blam");

	rv = process_file(blam, inputfile->name);

	lua_pushnil(L);
	lua_setglobal(L, "blam");

	blam->close(blam);
	return rv;
}

#if USE_ONION
int
galvinise_onion(const char *input, struct onion_response_t *res) {
	struct blam *blam;

	// Should have a value on top of the stack which is an
	// table, which will be the current environment
	if (lua_gettop(L) < 1 || !lua_istable(L, -1)) {
		lua_newtable(L);
	}

	lua_newtable(L);
	lua_getglobal(L, "_G");
	lua_setfield(L, -2, "__index");
	lua_setmetatable(L, -2);

	gref = luaL_ref(L, LUA_REGISTRYINDEX);

	// FIXME: Should be in the registry
	blam = blam_onion_init(NULL, res);
	lua_pushlightuserdata(L, blam);
	lua_setglobal(L, "blam");

	process_file(blam, input);

	lua_pushnil(L);
	lua_setglobal(L, "blam");
	talloc_free(blam);

	luaL_unref(L, LUA_REGISTRYINDEX, gref);

	return 0;
}
#endif

char *
galvinise_buf(const char *buf, size_t len) {
	struct blam *blam;
	char *out;

	// Should have a value on top of the stack which is an
	// table, which will be the current environment
	if (lua_gettop(L) < 1 || !lua_istable(L, -1)) {
		lua_newtable(L);
	}

	lua_newtable(L);
	lua_getglobal(L, "_G");
	lua_setfield(L, -2, "__index");
	lua_setmetatable(L, -2);

	gref = luaL_ref(L, LUA_REGISTRYINDEX);

	// FIXME: Should be in the registry
	blam = blam_buf_init(NULL);
	lua_pushlightuserdata(L, blam);
	lua_setglobal(L, "blam");

	if (len == 0) {
		len = strlen(buf);
	}
	process_internal("<buffer>", buf, len, blam);

	lua_pushnil(L);
	lua_setglobal(L, "blam");

	luaL_unref(L, LUA_REGISTRYINDEX, gref);

	out = blam_buf_get(blam, NULL);

	talloc_free(blam);

	return out;
}

int
process_file(struct blam *blam, const char *infilename) {
	const char *inaddr;
	static bool useread = false;
	int fd;
	struct stat st;

	fd = open(infilename, O_RDONLY);
	if (fd == -1) {
		fprintf(stderr, "Unable to open '%s': %s\n", infilename,
				strerror(errno));
		return -1;
	}
	if (galvinise_deps)
		fprintf(galvinise_deps, " %s", infilename);

	fstat(fd, &st);
	
	inaddr = MAP_FAILED;
	if (!useread) {
		inaddr = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
		if (inaddr == MAP_FAILED) {
			if (useread) {
				printf("Unable to mmap %s: %s\n",
						infilename,
						strerror(errno));
				printf("Falling back to read from here");
				useread = true;
			}
		}
	}
	if (inaddr == MAP_FAILED)
		inaddr = diskslurp(fd, st.st_size);

	close(fd);

	if (inaddr == NULL || inaddr == MAP_FAILED) {
		perror("mmap");
		return -1;
	}

	process_internal(infilename, inaddr, st.st_size, blam);

	if (useread)
		talloc_free((void *)inaddr);
	else
		munmap((void *)inaddr, st.st_size);

	return 0;
}


static int
process_internal(const char *name, const char *in, int len, struct blam *blam) {
	struct galv_source src = {
		.prev = cur_source,
		.name = name,
		.start = in,
		.end = in + len,
		.at = in,
		.scan_pos = in,
		.scan_line = 1,
	};
	const char *end;
	const char *p;
	const char *test;
	int nbytes;
	bool iscall;

	cur_source = &src;

	p = in;
	end = p + len;

	while (p < end) {
		nbytes = strcspn(p, "${");
		if (nbytes > end - p) nbytes = end - p;
		blam->write(blam, p, nbytes);
		p += nbytes;
		test = p;
		if (p == end) break;
		src.at = p;
		if (*p != '$' && strncmp(p, "{{", 2) && strncmp(p, "{-{", 3)) {
			blam->write(blam, p, 1);
			p += 1;
			continue;
		}

		/* FIXME: Test this throughly */
		if (strncmp(p, "{-{", 3) == 0) {
			p = slurp_comment(test + 3, end);
			if (p == NULL) {
				report_error(&src, test, 0,
						"warning: unterminated comment "
						"('{-{' with no '}-}'); "
						"ignoring the rest of the file");
				p = end;
			}
		} else if (*test == '{') {
			const char *close;

			const char *bad;
			const char *what;

			p += 2;
			close = find_block_end(p, end, &bad, &what);
			if (close == NULL) {
				report_error(&src, bad, 0, "unterminated %s",
						what);
				exit(1);
			}
			if (eval_lua(blam, p, close - p, test) != 0) {
				exit(1);
			}
			p = close + 2;
		} else {
			// Handle '$'
			p ++;
			if (*p == '$') {
				// $$ outputs $
				blam->write(blam, "$", 1);
				p ++;
				continue;
			}
			nbytes = extract_symbol(p, &iscall);
			if (nbytes == 0) {
				// Not a symbol
				blam->write(blam, "$", 1);
			} else if (iscall) {
				if (eval_inline(blam, p, nbytes) != 0) {
					exit(1);
				}
			} else {
				if (eval_symbol(blam, p, nbytes) != 0) {
					exit(1);
				}
			}
			p += nbytes;
		}
	}

	cur_source = src.prev;
	return 0;
}

/**
 * Get the (1-based) line number of pos in src.
 */
static int
source_line(struct galv_source *src, const char *pos) {
	const char *p;

	if (pos < src->scan_pos) {
		src->scan_pos = src->start;
		src->scan_line = 1;
	}
	p = src->scan_pos;
	while ((p = memchr(p, '\n', pos - p))) {
		src->scan_line ++;
		p ++;
	}
	src->scan_pos = pos;
	return src->scan_line;
}

/**
 * Print lines first..last of src, marking lines mark1 and mark2.
 */
static void
print_lines(struct galv_source *src, int first, int last, int mark1,
		int mark2) {
	const char *p, *eol;
	int line = 1;

	for (p = src->start ; p < src->end && line <= last ; line ++) {
		eol = memchr(p, '\n', src->end - p);
		if (eol == NULL) eol = src->end;
		if (line >= first) {
			fprintf(stderr, "%s %4d | %.*s\n",
					line == mark1 || line == mark2 ?
					">" : " ",
					line, (int)(eol - p), p);
		}
		p = eol + 1;
	}
}

/**
 * Report an error at a location in a template, then print the template lines
 * around it, and which files included it.
 *
 * If errline is non-zero, it is the line to mark, else the line of 'at'.
 */
static void
report_error(struct galv_source *src, const char *at, int errline,
		const char *fmt, ...) {
	const char *line_start;
	int line, col;
	va_list ap;

	line = source_line(src, at);
	for (line_start = at ; line_start > src->start && line_start[-1] != '\n' ;
			line_start --)
		;
	col = at - line_start + 1;
	if (errline <= 0) errline = line;

	fprintf(stderr, "%s:%d:%d: ", src->name, line, col);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fprintf(stderr, "\n");

	report_context(src, line, errline);
}

/**
 * Print the template lines around 'errline' (and 'line', where the failing
 * block starts), then the include chain.
 */
static void
report_context(struct galv_source *src, int line, int errline) {
	struct galv_source *inc;
	int first, last;

	// Show the template around the error, and the block it came from
	// if that is somewhere else (e.g. a function defined earlier).
	first = errline - 2;
	last = errline + 2;
	if (line < first - 1 || line > last + 1) {
		print_lines(src, line, line, line, errline);
		fprintf(stderr, "       ...\n");
	} else {
		first = MIN(first, line);
		last = MAX(last, line);
	}
	print_lines(src, MAX(first, 1), last, line, errline);

	for (inc = src->prev ; inc ; inc = inc->prev) {
		fprintf(stderr, "  included from %s:%d\n", inc->name,
				source_line(inc, inc->at));
	}
}

/**
 * If p starts a Lua long bracket ("[[", "[==[", ...) return its level (number
 * of '='), else -1.
 */
static int
long_bracket_level(const char *p, const char *end) {
	const char *q = p + 1;

	if (p >= end || *p != '[') return -1;
	while (q < end && *q == '=') q ++;
	if (q < end && *q == '[') return q - p - 1;
	return -1;
}

/**
 * Find the end of a long bracket of the given level, opened at p.  Returns
 * the first byte after the closing bracket, or NULL.
 */
static const char *
long_bracket_end(const char *p, const char *end, int level) {
	const char *q;

	p += level + 2;
	while ((p = memchr(p, ']', end - p))) {
		for (q = p + 1 ; q < end && *q == '=' ; q ++)
			;
		if (q < end && *q == ']' && q - p - 1 == level)
			return q + 1;
		p ++;
	}
	return NULL;
}

/**
 * Find the "}}" closing a {{ Lua block whose code starts at p.
 *
 * Skips Lua strings, long strings and comments, and balanced { }, so code
 * like {{ t = {a = {b = "}}"}} }} works.  A "}}" in a -- line comment still
 * ends the block, so {{ x = 1 -- note }} works.
 *
 * Returns a pointer to the closing "}}", or NULL with *bad pointing at what
 * was not terminated and *what describing it.
 */
static const char *
find_block_end(const char *p, const char *end, const char **bad,
		const char **what) {
	const char *start = p - 2;
	const char *open_brace = NULL;	// Outermost unclosed '{'
	const char *open_string = NULL;	// Last string cut off by a newline
	const char *ate_close = NULL;	// A '{' whose '}' was the first of "}}"
	const char *q;
	int depth = 0;
	int level;

	while (p < end) {
		switch (*p) {
		case '"':
		case '\'':
			// A short string ends at its quote, or (as a Lua syntax
			// error) at a newline.
			for (q = p + 1 ; q < end && *q != *p && *q != '\n' ; q ++) {
				if (*q == '\\') q ++;
			}
			if (q >= end) {
				*bad = p;
				*what = "string in Lua block";
				return NULL;
			}
			if (*q == '\n') open_string = p;
			p = q + 1;
			continue;
		case '[':
			level = long_bracket_level(p, end);
			if (level < 0) break;
			q = long_bracket_end(p, end, level);
			if (q == NULL) {
				*bad = p;
				*what = "long string ('[[') in Lua block";
				return NULL;
			}
			p = q;
			continue;
		case '-':
			if (p + 1 >= end || p[1] != '-') break;
			p += 2;
			level = long_bracket_level(p, end);
			if (level >= 0) {
				q = long_bracket_end(p, end, level);
				if (q == NULL) {
					*bad = p - 2;
					*what = "long comment ('--[[') in Lua block";
					return NULL;
				}
				p = q;
				continue;
			}
			// Line comment.
			for ( ; p < end && *p != '\n' ; p ++) {
				if (depth == 0 && *p == '}' && p + 1 < end &&
						p[1] == '}')
					return p;
			}
			continue;
		case '{':
			if (depth ++ == 0) open_brace = p;
			break;
		case '}':
			if (depth == 0 && p + 1 < end && p[1] == '}')
				return p;
			if (depth == 1 && p + 1 < end && p[1] == '}' &&
					ate_close == NULL)
				ate_close = open_brace;
			if (depth > 0) depth --;
			break;
		}
		p ++;
	}

	// No end found: blame the most likely culprit.
	if (open_string) {
		*bad = open_string;
		*what = "string in Lua block";
	} else if (depth > 0 || ate_close) {
		*bad = depth > 0 ? open_brace : ate_close;
		*what = "'{' in Lua block (no matching '}', so '}}' was "
			"not seen as the end of the block)";
	} else {
		*bad = start;
		*what = "Lua block ('{{' with no '}}')";
	}
	return NULL;
}

/**
 *  Read in the length of a comment.
 *
 *  @p The opening byte of the comment.
 *  @returns The first byte after the comment or NULL
 * FIXME: Can still fall of the end if } is last character.
 *  Should use end - 3 or something.
 */
static const char *
slurp_comment(const char *p, const char *end) {
	while (true) {
		p = memchr(p, '}', end - p);
		if (p == NULL) {
			// Terminator not found
			return NULL;
		}
		if (end - p >= 3 && p[1] == '-' && p[2] == '}') {
			return p + 3;
		}
		p ++;
	}

	// FIXME: Check length of buffer.
	// FIXME: Handle this error
	assert(!"Unterminated comment");
	return p;
}


/* start points at the first character */
/**
 * process a $foo style symbol
 */
static int
extract_symbol(const char *start, bool *iscall) {
	const char *p;
	int depth = 0;
	int brackets = 0;

	if (iscall) *iscall = false;

	p = start;
	if (!isalpha(*p)) {
		// We don't allow symbols to start with digits - probably
		// a price,  return..
		return 0;
	}

	while (isalnum(*p) || *p == '[' || (*p == ']' && brackets > 0) ||
			*p == '.' || *p == ':' || *p == '_') {
		if (*p == '[') {
			brackets ++;
			if (iscall) *iscall = true;
		}
		if (*p == ']') brackets --;
		p ++;
	}

	// Not a call, lets return
	if (*p != '(') {
		p --;
		// Back out any trailing punctuation ("$total: 5", "$x.")
		while (p > start && (*p == '.' || *p == ':')) p --;
		p ++;
		return p - start;
	}

	if (iscall) *iscall = true;

	while (*p != ')' || depth > 1) {
		if (*p == '(') depth ++;
		if (*p == ')') depth --;
		p ++;
	}
	p ++; // grab the last ')'
	return p - start;
}

/**
 * Eval a $ style symbol. The string passed in is the unprocessed symbol.
 * It may include .
 */
static int
eval_symbol(struct blam *blam, const char *sym, int len) {
	// sym - 1 is the '$'
	if (walk_symbol(sym, len, sym - 1) != 0)
		return -1;

	write_object(blam, L, -1);
	lua_pop(L, 1);

	return 0;
}

/**
 * Evaluate an inline symbol of the form $foo(7)
 */
static int
eval_inline(struct blam *blam, const char *sym, int len) {
	// FIXME: Restrict environment for 5.2+
	if (eval_chunk("return ", sym, len, sym - 1, 1) != 0)
		return -1;
	write_object(blam, L, -1);
	lua_pop(L, 1);

	return 0;
}

static int
write_object(struct blam *blam, lua_State *L, int index) {
	const char *value = NULL;
	size_t len;

	switch (lua_type(L, index)) {
	case LUA_TNIL:
		value = "nil"; len = 3;
		break;
	case LUA_TNUMBER:
	case LUA_TSTRING:
		value = lua_tolstring(L, index, &len);
		break;
	case LUA_TBOOLEAN:
		if (lua_toboolean(L, index)) {
			value = "true";
			len = 4;
		} else {
			value = "false";
			len = 5;
		}
		break;
	case LUA_TLIGHTUSERDATA:
		value = "user data";
		len = 9;
		break;
	case LUA_TUSERDATA:
		luaL_callmeta(L, index, "__tostring");
		value = lua_tolstring(L, -1, &len);
		lua_pop(L, 1);
		break;
	case LUA_TTABLE:
	case LUA_TTHREAD:
	default:
		// FIXME: Call __tostring on table maybe?
		value = "???";
		len = 3;
		break;
	}

	if (value)
		blam->write(blam, value, len);
	return !!value;
}

/**
 * lua_CFunction: given the environment table and a string "x.y.z", gets x,
 * then y, then z.  Returns the value and, if it is nil, the length of the
 * prefix that was nil (so "x" if x itself is undefined).  Run under
 * lua_pcall, as indexing a non-table raises an error.
 */
static int
lookup_symbol(lua_State *L) {
	size_t len;
	const char *sym = lua_tolstring(L, 2, &len);
	const char *p, *seg = sym, *end = sym + len;

	lua_pushvalue(L, 1);
	do {
		p = memchr(seg, '.', end - seg);
		if (p == NULL) p = end;
		lua_pushlstring(L, seg, p - seg);
		lua_gettable(L, -2);
		lua_remove(L, -2);
		if (lua_isnil(L, -1)) {
			lua_pushinteger(L, p - sym);
			return 2;
		}
		seg = p + 1;
	} while (p < end);

	return 1;
}

/**
 * Look up a $x.y.z symbol.  On success, leaves the value on top of the
 * stack and returns 0.  If it is undefined (or not indexable) reports the
 * error at 'at' and returns -1.
 */
static int
walk_symbol(const char *sym, int len, const char *at) {
	int base = lua_gettop(L);
	int rv;

	lua_pushcfunction(L, lookup_symbol);
	lua_rawgeti(L, LUA_REGISTRYINDEX, gref);
	lua_pushlstring(L, sym, len);
	rv = lua_pcall(L, 2, 2, 0);
	if (rv == LUA_OK && !lua_isnil(L, -2)) {
		lua_pop(L, 1);
		return 0;
	}

	if (rv == LUA_OK) {
		int undef = lua_tointeger(L, -1);

		if (undef == len)
			fprintf(stderr, "\"%.*s\" not defined on %s:%d\n",
					len, sym, cur_source->name,
					source_line(cur_source, at));
		else
			fprintf(stderr, "\"%.*s\" not defined (looking up "
					"\"%.*s\") on %s:%d\n",
					undef, sym, len, sym, cur_source->name,
					source_line(cur_source, at));
	} else {
		fprintf(stderr, "Cannot look up \"%.*s\" on %s:%d: %s\n",
				len, sym, cur_source->name,
				source_line(cur_source, at),
				lua_tostring(L, -1));
	}
	report_context(cur_source, source_line(cur_source, at),
			source_line(cur_source, at));
	lua_settop(L, base);
	return -1;
}

/**
 * Feeds a template block to lua_load().  The block is preceded by enough
 * newlines that Lua's line numbers match the template's, so errors and
 * tracebacks point at the real line.
 */
struct chunk_reader {
	int newlines;
	const char *prefix;
	const char *code;
	size_t len;
};

static const char *
chunk_read(lua_State *L, void *data, size_t *size) {
	static const char newlines[] =
		"\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n"
		"\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n";
	struct chunk_reader *cr = data;
	const char *out;

	(void)L;
	if (cr->newlines > 0) {
		*size = MIN((size_t)cr->newlines, sizeof(newlines) - 1);
		cr->newlines -= *size;
		return newlines;
	}
	if (cr->prefix) {
		out = cr->prefix;
		*size = strlen(out);
		cr->prefix = NULL;
		return out;
	}
	out = cr->code;
	*size = cr->len;
	cr->code = NULL;
	cr->len = 0;
	return out;
}

/* Line in the current template where the last Lua error happened, or 0. */
static int lua_error_line;

/**
 * Message handler for lua_pcall: find the template line the error came from
 * and add a traceback.
 */
static int
lua_error_handler(lua_State *L) {
	const char *msg = lua_tostring(L, 1);
	lua_Debug ar;
	int level;

	if (msg == NULL) {
		if (luaL_callmeta(L, 1, "__tostring") &&
				lua_type(L, -1) == LUA_TSTRING)
			msg = lua_tostring(L, -1);
		else
			msg = lua_pushfstring(L, "(error object is a %s value)",
					luaL_typename(L, 1));
	}

	// The innermost frame running template code is the line to show.
	// (Functions defined in earlier blocks count as template code too.)
	lua_error_line = 0;
	for (level = 0 ; lua_getstack(L, level, &ar) ; level ++) {
		lua_getinfo(L, "Sl", &ar);
		if (ar.currentline > 0 && cur_source &&
				ar.source[0] == '@' &&
				strcmp(ar.source + 1, cur_source->name) == 0) {
			lua_error_line = ar.currentline;
			break;
		}
	}

	luaL_traceback(L, L, msg, 1);
	return 1;
}

/**
 * Load and run a piece of template Lua: prefix (may be NULL) followed by
 * len bytes of code, which starts at 'at' in the current template.  On
 * success leaves nresults values on the stack.  On failure reports the error
 * and returns -1.
 */
static int
eval_chunk(const char *prefix, const char *code, int len, const char *at,
		int nresults) {
	struct chunk_reader cr = {
		.prefix = prefix,
		.code = code,
		.len = len,
	};
	char chunkname[PATH_MAX + 2];
	int base, rv;

	cr.newlines = source_line(cur_source, at) - 1;
	snprintf(chunkname, sizeof(chunkname), "@%s", cur_source->name);

	rv = lua_load(L, chunk_read, &cr, chunkname, "t");
	if (rv != LUA_OK) {
		const char *msg = lua_tostring(L, -1);
		int line = 0;
		size_t n = strlen(cur_source->name);

		// Message is "<name>:<line>: <error>"
		if (msg && strncmp(msg, cur_source->name, n) == 0 &&
				msg[n] == ':')
			line = atoi(msg + n + 1);
		report_error(cur_source, at, line, "Lua syntax error:\n%s", msg);
		lua_pop(L, 1);
		return -1;
	}

	base = lua_gettop(L);
	lua_pushcfunction(L, lua_error_handler);
	lua_insert(L, base);
	rv = lua_pcall(L, 0, nresults, base);
	lua_remove(L, base);
	if (rv != LUA_OK) {
		report_error(cur_source, at, lua_error_line, "Lua %s:\n%s",
				rv == LUA_ERRMEM ? "out of memory" :
				rv == LUA_ERRERR ? "error in error handler" :
				"runtime error",
				lua_tostring(L, -1));
		lua_pop(L, 1);
		return -1;
	}
	return 0;
}

static int
eval_lua(struct blam *blam, const char *block, int len, const char *at) {
	// FIXME: Restrict environment
	// FIXME: Should use LUA_MULTRET
	if (eval_chunk(NULL, block, len, at, 1) != 0)
		return -1;

	if (lua_isstring(L, -1)) {
		blam->write_string(blam, lua_tostring(L, -1));
	}
	lua_pop(L, 1);

	return 0;
}


/**
 * Include another file at the current location.
 *
 * FIXME: Recursion.
 */
static int
galv_lua_include(lua_State *L) {
	struct blam *blam;
	const char *name;
	struct galv_file include;

	name = lua_tostring(L, lua_gettop(L));

	include.name = name;
	include.outfile = NULL;
	include.next = NULL;
	lua_getglobal(L, "blam"); // FIXME: check
	blam = lua_touserdata(L, -1);
	lua_pop(L, 1);
	if (process_file(blam, include.name)) {
		fprintf(stderr, "Process file failed\n");
		exit(1);
	}

	lua_pushboolean(L, 1);
	return 1;
}

/**
 * require(), as Lua's own (the upvalue), but also lists the module's file
 * as a dependency.  The file is found with package.searchpath, so it is
 * listed even if an earlier template already loaded the module.
 */
static int
galv_lua_require(lua_State *L) {
	static const char *paths[] = { "path", "cpath" };
	int i, n;

	luaL_checkstring(L, 1);
	lua_settop(L, 1);
	lua_pushvalue(L, lua_upvalueindex(1));
	lua_pushvalue(L, 1);
	lua_call(L, 1, LUA_MULTRET);
	n = lua_gettop(L) - 1;

	if (galvinise_deps) {
		lua_getglobal(L, "package");
		for (i = 0 ; i < 2 ; i ++) {
			lua_getfield(L, -1, "searchpath");
			lua_pushvalue(L, 1);
			lua_getfield(L, -3, paths[i]);
			lua_call(L, 2, 1);
			if (lua_isstring(L, -1)) {
				fprintf(galvinise_deps, " %s", lua_tostring(L, -1));
				break;
			}
			lua_pop(L, 1);
		}
		lua_settop(L, n + 1);
	}
	return n;
}

/**
 *  Include another file; don't process as gvz file however
 */
static int
galv_lua_includeraw(lua_State *L) {
	struct blam *blam;
	const char *name;
	char *buf;
	struct stat st;

	name = lua_tostring(L, lua_gettop(L));

	lua_getglobal(L, "blam"); // FIXME: check
	blam = lua_touserdata(L, -1);
	lua_pop(L, 1);

	{
		int fd;
		fd = open(name, O_RDONLY);
		if (fd == -1) {
			fprintf(stderr, "Unable to open '%s': %s\n", name,
					strerror(errno));
			return -1;
		}
		if (galvinise_deps)
			fprintf(galvinise_deps, " %s", name);

		fstat(fd, &st);
		buf = malloc(st.st_size + 1);
		buf[st.st_size] = 0;
		read(fd, buf, st.st_size);
		close(fd);;
	}

	blam->write(blam, buf, st.st_size);

	free(buf);

	lua_pushboolean(L, 1);
	return 1;
}

/**
 * Send a string to blam to out to output.
 *
 */
static int
galv_lua_outraw(lua_State *L) {
	struct blam *blam;
	int i, n;

	n = lua_gettop(L);
	/* FIXME: I should use the registry for this */
	lua_getglobal(L, "blam"); // FIXME: check
	blam = lua_touserdata(L, -1);
	lua_pop(L, 1);

	for (i = 1 ; i <= n ; i ++) {
		write_object(blam, L, i);
	}
	// Make sure strings are valid
	blam->flush(blam);

	return 0;
}

static int
galv_table_count(lua_State *lua, int table){
        int count = 0;
        if (!lua_istable(lua, table))
                return -1;
        lua_pushnil(lua);  /* first key */
        while (lua_next(lua, table) != 0) {
                count ++;
                lua_pop(lua, 1);
        }
        return count;
}

void
galv_stack_dump(lua_State *lua,const char *msg,...){
	int i,n,st;
	const char *str;
	va_list ap;

	if (!msg)
		printf("Current Lua Stack:");
	else {
		va_start(ap, msg);
		vprintf(msg, ap);
		va_end(ap);
	}
	n = lua_gettop(lua);
	if (n == 0){
		printf("\n\tEmpty stack\n");
		return;
	} else if (n < 0){
		printf("\n\tMassive stack corruption: Top is %d\n",n);
		assert(n >= 0);
		return;
	}
	printf("\n");
	for (i = 1; i <= n; i++){
		printf("%7d: %s ",i, lua_typename(lua,lua_type(lua,i)));
		switch (lua_type(lua,i)){
			case LUA_TNIL:
				printf(" nil\n");
				break;
			case LUA_TNUMBER:
				printf(" %lf\n",lua_tonumber(lua,i));
				break;
			case LUA_TBOOLEAN:
				printf(" %s\n", lua_toboolean(lua,i) ? "true":"false");
				break;
			case LUA_TSTRING:
				printf(" '%s'\n", lua_tostring(lua,i));
				break;
			case LUA_TLIGHTUSERDATA:
				printf(" %p\n", lua_touserdata(lua,i));
				break;
			case LUA_TTABLE:
				lua_pushstring(lua, "__mode");
				lua_rawget(lua,i);
				if (lua_isnil(lua, -1))
					lua_pop(lua,1);
				else {
					const char *m = lua_tostring(lua, -1);
					printf("Weak");
					if (strchr(m,'k')) printf(" keys");
					if (strchr(m,'v')) printf(" values");
					lua_pop(lua,1);
				}
				printf(" %d items (%d array items)",
						galv_table_count(lua,i),
						(int)lua_rawlen(lua,i));
				if (luaL_callmeta(lua, i, "__tostring")){
					str = lua_tostring(lua,-1);
					printf("\t%s\n",str);
					lua_pop(lua,1);
				}
				printf("[%p]\n",lua_topointer(lua,i));
				lua_getfield(lua, i, "name");
				if (lua_isstring(lua,-1)){
					printf("\t\tName is %s\n",lua_tostring(lua,-1));
				}
				lua_pop(lua,1);
				if (lua_getmetatable(L, i)) {
					printf("\t\tHas metatable\n");
					lua_pop(L, 1);
				}
				break;
			case LUA_TTHREAD:
				{
				lua_State *thread = lua_tothread(lua, i);
				st = lua_status(thread);
				if (st == 0) printf(" %d Okay",st);
				else if (st == LUA_YIELD) printf(" %d yeild\n",st);
				else if (st == LUA_ERRRUN) printf(" %d Error Run\n",st);
				else if (st == LUA_ERRSYNTAX)
					printf(" %d Error Syntax\n",st);
				else if (st == LUA_ERRMEM)
					printf(" %d Error Memory\n",st);
				else if (st == LUA_ERRERR)
					printf(" %d Error Error\n",st);
				}
				break;
			case LUA_TFUNCTION:
				printf(" (%p)\n", lua_topointer(lua,i));
				break;
			default:
				if (lua_getmetatable(lua, i)) {
					printf("has metatable");
					lua_pop(L, 1); // pop the metatable off
				}
				if (luaL_callmeta(lua, i, "__tostring")){
					str = lua_tostring(lua,-1);
					lua_pop(lua,1);
					printf(" %s\n",str);
				} else {
					printf(" (no __tostring function)\n");
				}
		}
	}
}
