/* Turns a line of text into a pipeline of commands. */

#include "parse.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* Longest line we will parse. A shell that grows its buffer without limit can
 * be made to allocate from the keyboard; a fixed cap with a clear error is
 * easier to reason about. */
#define MAX_LINE 4096

static int is_special(char c) { return c == '|' || c == '<' || c == '>' || c == '&'; }

/* Grows *buf so that at least need bytes fit, doubling each time. */
static int grow(char **buf, size_t *cap, size_t need) {
    if (need <= *cap) return 0;
    size_t next = *cap;
    while (next < need) next *= 2;
    char *bigger = realloc(*buf, next);
    if (bigger == NULL) return -1;
    *buf = bigger;
    *cap = next;
    return 0;
}

/* Reads one word starting at *i into a freshly allocated string.
 *
 * A quoted section keeps its spaces and loses its quotes, which is the part
 * people actually depend on: `echo "a  b"` must print two spaces. Backslash
 * escapes \" and \\ both inside and outside quotes.
 *
 * The word is allocated rather than carved out of the line because the line has
 * to stay intact: a shell that eats its own input cannot report a syntax error
 * with the original text still in it.
 */
static int read_word(const char *line, size_t *i, char **out) {
    size_t cap = 32;
    size_t w = 0;
    char *word = malloc(cap);
    if (word == NULL) return -1;

    int in_quote = 0;
    while (line[*i] != '\0') {
        char c = line[*i];
        if (in_quote) {
            if (c == '"') {
                in_quote = 0;
                (*i)++;
                continue;
            }
            if (c == '\\' && (line[*i + 1] == '"' || line[*i + 1] == '\\')) {
                c = line[*i + 1];
                (*i)++;
            }
            if (grow(&word, &cap, w + 2) != 0) {
                free(word);
                return -1;
            }
            word[w++] = c;
            (*i)++;
            continue;
        }
        if (c == '"') {
            in_quote = 1;
            (*i)++;
            continue;
        }
        if (isspace((unsigned char)c) || is_special(c)) break;
        if (c == '\\' && line[*i + 1] != '\0') {
            c = line[*i + 1];
            (*i)++;
        }
        if (grow(&word, &cap, w + 2) != 0) {
            free(word);
            return -1;
        }
        word[w++] = c;
        (*i)++;
    }

    if (in_quote) {
        free(word);
        return -1; /* unterminated quote */
    }
    word[w] = '\0';
    *out = word;
    return 0;
}

int parse_line(const char *line, pipeline *out, const char **err) {
    memset(out, 0, sizeof(*out));
    *err = NULL;

    if (strlen(line) > MAX_LINE) {
        *err = "line too long";
        return -1;
    }

    size_t i = 0;
    size_t len = strlen(line);
    command *cur = &out->cmds[0];
    out->ncmds = 1;

    while (line[i] != '\0') {
        while (isspace((unsigned char)line[i])) i++;
        if (line[i] == '\0') break;

        char c = line[i];

        if (c == '#') break; /* comment to end of line */

        if (c == '|') {
            if (cur->argc == 0) {
                *err = "syntax error: empty command in pipeline";
                pipeline_free(out);
                return -1;
            }
            if (out->ncmds == MAX_CMDS) {
                *err = "too many commands in one pipeline";
                pipeline_free(out);
                return -1;
            }
            cur = &out->cmds[out->ncmds++];
            i++;
            continue;
        }

        if (c == '&') {
            /* "&&" is not implemented; say so rather than run something else. */
            if (line[i + 1] == '&') {
                *err = "&& is not supported";
                pipeline_free(out);
                return -1;
            }
            size_t j = i + 1;
            while (j < len && isspace((unsigned char)line[j])) j++;
            if (j < len) {
                *err = "& must be the last thing on the line";
                pipeline_free(out);
                return -1;
            }
            out->background = 1;
            i++;
            continue;
        }

        if (c == '<' || c == '>') {
            int append = 0;
            if (c == '>' && line[i + 1] == '>') {
                append = 1;
                i++;
            } else if (c == '<' && line[i + 1] == '<') {
                *err = "here-documents are not supported";
                pipeline_free(out);
                return -1;
            }
            i++;
            while (isspace((unsigned char)line[i])) i++;
            if (line[i] == '\0' || is_special(line[i])) {
                *err = c == '<' ? "syntax error: < needs a file" : "syntax error: > needs a file";
                pipeline_free(out);
                return -1;
            }
            char *file = NULL;
            if (read_word(line, &i, &file) != 0) {
                *err = "unterminated quote in redirect target";
                pipeline_free(out);
                return -1;
            }
            if (c == '<') {
                if (cur->in_file != NULL) {
                    free(file);
                    *err = "only one input redirect per command";
                    pipeline_free(out);
                    return -1;
                }
                cur->in_file = file;
            } else {
                if (cur->out_file != NULL) {
                    free(file);
                    *err = "only one output redirect per command";
                    pipeline_free(out);
                    return -1;
                }
                cur->out_file = file;
                cur->append = append;
            }
            continue;
        }

        char *word = NULL;
        if (read_word(line, &i, &word) != 0) {
            *err = "syntax error: unterminated quote";
            pipeline_free(out);
            return -1;
        }
        if (cur->argc == MAX_ARGS) {
            free(word);
            *err = "too many arguments";
            pipeline_free(out);
            return -1;
        }
        cur->argv[cur->argc++] = word;
        cur->argv[cur->argc] = NULL;
    }

    if (out->cmds[out->ncmds - 1].argc == 0) {
        if (out->ncmds == 1) {
            return 0; /* blank line */
        }
        *err = "syntax error: trailing |";
        pipeline_free(out);
        return -1;
    }
    return 0;
}

void pipeline_free(pipeline *p) {
    for (int c = 0; c < p->ncmds; c++) {
        for (int a = 0; a < p->cmds[c].argc; a++) {
            free(p->cmds[c].argv[a]);
            p->cmds[c].argv[a] = NULL;
        }
        free(p->cmds[c].in_file);
        free(p->cmds[c].out_file);
        p->cmds[c].in_file = NULL;
        p->cmds[c].out_file = NULL;
    }
    memset(p, 0, sizeof(*p));
}
