//#define _GNU_SOURCE 1

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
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

#include "galvinise.h"

struct blam;

// Given a filename, generate a name for the output.
static char *get_name(void *ctx, const char *name);

int process_file(struct blam *, struct galv_file *);

/*
 * Write the make rule for target: deps is " input dep...", and a file
 * read more than once is listed once.  With phony, also write an empty
 * rule for each dependency other than the input, as gcc -MP does, so make
 * does not fail if one is removed.
 */
static void
write_deps(const char *depfile, const char *target, char *deps, bool phony) {
	FILE *fp = stdout;
	char **files = NULL;
	char *dep;
	int i, n = 0;

	for (dep = strtok(deps, " ") ; dep ; dep = strtok(NULL, " ")) {
		for (i = 0 ; i < n && strcmp(files[i], dep) != 0 ; i ++)
			;
		if (i < n)
			continue;
		files = talloc_realloc(NULL, files, char *, n + 1);
		files[n ++] = dep;
	}

	if (depfile && !(fp = fopen(depfile, "w"))) {
		perror(depfile);
		exit(1);
	}
	fprintf(fp, "%s:", target);
	for (i = 0 ; i < n ; i ++)
		fprintf(fp, " %s", files[i]);
	fprintf(fp, "\n");
	for (i = 1 ; phony && i < n ; i ++)
		fprintf(fp, "\n%s:\n", files[i]);
	if (fp != stdout)
		fclose(fp);
	talloc_free(files);
}

/* Add an input file after cur, using (and clearing) *outfile if set. */
static struct galv_file *
add_file(struct galv_file *cur, const char *name, const char **outfile) {
	struct galv_file *file = talloc(cur, struct galv_file);

	if (cur)
		cur->next = file;
	file->next = NULL;
	file->name = name;
	if (*outfile) {
		file->outfile = *outfile;
		*outfile = NULL;
	} else {
		file->outfile = get_name(file, name);
	}
	return file;
}

int
usage(const char *command) {
	printf("Galvinise: A tin-plating, err, templating system\n");
	printf("\n");
	printf("Usage: %s <input files>\n", command);
	printf(" Writes data to file without the .gvz on the end\n");
	printf(" If input filename contains .gvz, the .gvz is removed\n");
	printf(" Otherwise output is written to the same name .out\n");
	printf("\n");
	printf(" -d VAR=value Define a value\n");
	printf(" -M Print make dependencies to stdout; write no output files\n");
	printf(" -MD Also write make dependencies to <outfile>.d\n");
	printf(" -MP With -M or -MD, add an empty rule for each dependency\n");
	printf(" -l <Lua> Lua code to be executed\n");
	printf(" -o <outfile> Where to write the output\n");
	printf(" -h Help\n");

	exit(0);
}

int
main(int argc, char **argv) {
	struct galv_file *cur = NULL, *first = NULL;
	static const struct option long_options[] = {
		{ "define", required_argument, 0, 'd' },
		{ "lua", required_argument, 0, 'l' },
		{ "output", required_argument, 0, 'o' },
		{ "verbose", no_argument, 0, 'v' },
		{ "help", no_argument, 0, 'h' },
		{ NULL, 0, 0, 0 },
	};
	// Leading '-': input files are returned in order (as 1), so each -o
	// applies to the file after it.
	const char *optstr = "-D:d:l:M::o:hv";
	int opt;
	lua_State *L;
	const char *outfile = NULL;
	char depmode = 0;	// 'M' for -M, 'D' for -MD
	bool phony = false;	// -MP
	
	L = galvinise_init(&argc, argv);

	/* Get options */
	while ((opt = getopt_long(argc, argv, optstr, long_options, NULL)) != -1) {
		switch (opt) {
		case 1:
			cur = add_file(cur, optarg, &outfile);
			if (!first)
				first = cur;
			break;
		case 'd':
		case 'D':
			galvinise_set_value_str(L, optarg);
			break;
		case 'l':
			printf("Lua script\n");
			break;
		case 'M':
			if (!optarg)
				depmode = 'M';
			else if (strcmp(optarg, "D") == 0)
				depmode = 'D';
			else if (strcmp(optarg, "P") == 0)
				phony = true;
			else
				usage(argv[0]);
			break;
		case 'o':
			outfile = optarg;
			break;
		case 'v':
			printf("Verbose\n");
			break;
		case 'h':
			usage(argv[0]);
			break;
		}
	}

	// Anything after "--" is an input file
	for ( ; argv[optind] ; optind ++) {
		cur = add_file(cur, argv[optind], &outfile);
		if (!first)
			first = cur;
	}

	if (outfile) {
		fprintf(stderr, "Galvinise: -o %s has no input file after it\n",
				outfile);
		exit(1);
	}

	if (cur == NULL) {
		fprintf(stderr, "Galvinise: No input files\n");
		exit(1);
	}

	for (cur = first ; cur ; cur = cur->next) {
		const char *target = cur->outfile;
		char *deps = NULL;
		size_t depslen;

		lua_newtable(L);
		// Collect the names first, so -MP can use them, and a failed
		// run leaves no half-written rule
		if (depmode)
			galvinise_deps = open_memstream(&deps, &depslen);
		if (depmode == 'M')
			cur->outfile = NULL;
		else
			printf("Galvinising: %s -> %s\n", cur->name, cur->outfile);
		if (galvinise(cur))
			exit(1);
		if (depmode) {
			fclose(galvinise_deps);
			galvinise_deps = NULL;
			write_deps(depmode == 'D' ?
					talloc_asprintf(cur, "%s.d", target) : NULL,
					target, deps, phony);
			free(deps);
		}
	}

	exit(0);
}

static char *
get_name(void *ctx, const char *name) {
	char *outfile, *p, *q;

	if ((p = strstr(name, ".gvz"))) {
		outfile = talloc_size(ctx, strlen(name) - 3);
		strncpy(outfile, name, p - name);
		q = outfile + (p - name);
		p += 4; /* sizeof(.gvz) */
		if (*p == 0)
			*q = 0;
		else {
			strcpy(q, p);
		}
	} else {
		outfile = talloc_asprintf(ctx, "%s.out", name);
	}
	return outfile;
}
