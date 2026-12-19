/* Parsing for minish: one line of text into a pipeline of commands.
 *
 * The parser is deliberately a single pass over the line. A shell's real
 * grammar is huge, but the shape that matters here is:
 *
 *     command [args] [< file] [> file | >> file] [| command ...] [&]
 */
#ifndef MINISH_PARSE_H
#define MINISH_PARSE_H

#define MAX_ARGS 64
#define MAX_CMDS 16

/* One command in a pipeline, with its own redirections. */
typedef struct {
    char *argv[MAX_ARGS + 1]; /* NULL terminated, for execvp */
    int argc;
    char *in_file;  /* from "< file", or NULL */
    char *out_file; /* from "> file" or ">> file", or NULL */
    int append;     /* 1 when the redirect was >> */
} command;

/* A whole line: one or more commands, optionally in the background. */
typedef struct {
    command cmds[MAX_CMDS];
    int ncmds;
    int background;
} pipeline;

/* Parses one line into out, allocating each word.
 *
 * Returns 0 on success, -1 on a syntax error with a message in *err.
 * The caller owns the words and must call pipeline_free when done, which also
 * makes it safe to parse the same line twice: parsing does not modify the line.
 */
int parse_line(const char *line, pipeline *out, const char **err);

/* Frees every word the parse allocated and zeroes the pipeline. */
void pipeline_free(pipeline *p);

#endif /* MINISH_PARSE_H */
