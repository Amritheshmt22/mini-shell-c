/* minish: a small Unix shell.
 *
 * What it does: reads a line, parses it into a pipeline, runs it. That is the
 * whole program. Everything interesting is in how the pieces are connected:
 * pipes are two file descriptors and a fork, redirection is dup2, and a builtin
 * has to run in the shell's own process or `cd` would change a directory in a
 * child that immediately exits.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "parse.h"

#define MINISH_VERSION "1.0.0"

static int last_status = 0;
static int job_number = 0;

/* --- builtins ------------------------------------------------------------ */

typedef int (*builtin_fn)(command *cmd);

static int builtin_cd(command *cmd) {
    const char *target;
    if (cmd->argc > 2) {
        fprintf(stderr, "minish: cd: too many arguments\n");
        return 1;
    }
    if (cmd->argc == 1) {
        target = getenv("HOME");
        if (target == NULL) {
            fprintf(stderr, "minish: cd: HOME is not set\n");
            return 1;
        }
    } else {
        target = cmd->argv[1];
    }
    if (chdir(target) != 0) {
        fprintf(stderr, "minish: cd: %s: %s\n", target, strerror(errno));
        return 1;
    }
    return 0;
}

static int builtin_pwd(command *cmd) {
    char buf[4096];
    (void)cmd;
    if (getcwd(buf, sizeof(buf)) == NULL) {
        fprintf(stderr, "minish: pwd: %s\n", strerror(errno));
        return 1;
    }
    printf("%s\n", buf);
    return 0;
}

static int builtin_echo(command *cmd) {
    for (int i = 1; i < cmd->argc; i++) {
        if (i > 1) putchar(' ');
        fputs(cmd->argv[i], stdout);
    }
    putchar('\n');
    return 0;
}

static int builtin_status(command *cmd) {
    (void)cmd;
    printf("%d\n", last_status);
    return 0;
}

static int builtin_help(command *cmd) {
    (void)cmd;
    printf("minish %s - a small Unix shell\n\n", MINISH_VERSION);
    printf("builtins: cd [dir], pwd, echo [args], status, help, exit [code]\n");
    printf("operators: | < > >> &   (one & at the end sends the line to the background)\n");
    printf("anything else is looked up on PATH and run with execvp\n");
    return 0;
}

typedef struct {
    const char *name;
    builtin_fn fn;
} builtin_entry;

static const builtin_entry BUILTINS[] = {
    {"cd", builtin_cd},
    {"pwd", builtin_pwd},
    {"echo", builtin_echo},
    {"status", builtin_status},
    {"help", builtin_help},
    {NULL, NULL},
};

static builtin_fn find_builtin(const char *name) {
    for (const builtin_entry *b = BUILTINS; b->name != NULL; b++) {
        if (strcmp(b->name, name) == 0) return b->fn;
    }
    return NULL;
}

/* --- execution ----------------------------------------------------------- */

/* Applies "< file" and "> file" to the current process.
 *
 * dup2 replaces the existing descriptor, so doing this after wiring up a pipe
 * means a redirect wins over the pipe, which is the behaviour people expect
 * from `cmd | other > out`. */
static int apply_redirects(const command *cmd) {
    if (cmd->in_file != NULL) {
        int fd = open(cmd->in_file, O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "minish: %s: %s\n", cmd->in_file, strerror(errno));
            return -1;
        }
        if (dup2(fd, STDIN_FILENO) < 0) {
            close(fd);
            return -1;
        }
        close(fd);
    }
    if (cmd->out_file != NULL) {
        int flags = O_WRONLY | O_CREAT | (cmd->append ? O_APPEND : O_TRUNC);
        int fd = open(cmd->out_file, flags, 0644);
        if (fd < 0) {
            fprintf(stderr, "minish: %s: %s\n", cmd->out_file, strerror(errno));
            return -1;
        }
        if (dup2(fd, STDOUT_FILENO) < 0) {
            close(fd);
            return -1;
        }
        close(fd);
    }
    return 0;
}

/* Resolves a command name to an executable path.
 *
 * The search is done here rather than left to execvp because the two failures
 * have different meanings and different exit statuses: "not on PATH at all"
 * (127) and "found but not executable" (126). execvp reports both through
 * errno, and errno alone is not reliable enough to tell them apart.
 *
 * Returns 0 when found, -1 when not found, -2 when found but not executable.
 */
static int resolve_command(const char *name, char *out, size_t cap) {
    if (strchr(name, '/') != NULL) {
        if (access(name, F_OK) != 0) return -1;
        if (access(name, X_OK) != 0) return -2;
        snprintf(out, cap, "%s", name);
        return 0;
    }

    const char *path = getenv("PATH");
    if (path == NULL || *path == '\0') path = "/usr/local/bin:/usr/bin:/bin";

    int saw_non_executable = 0;
    const char *start = path;
    while (1) {
        const char *end = strchr(start, ':');
        size_t len = (end != NULL) ? (size_t)(end - start) : strlen(start);
        /* An empty component means the current directory, as in POSIX. */
        const char *dir = (len == 0) ? "." : start;
        size_t dir_len = (len == 0) ? 1 : len;
        snprintf(out, cap, "%.*s/%s", (int)dir_len, dir, name);
        if (access(out, F_OK) == 0) {
            if (access(out, X_OK) == 0) return 0;
            saw_non_executable = 1;
        }
        if (end == NULL) break;
        start = end + 1;
    }
    return saw_non_executable ? -2 : -1;
}

/* Runs a command in a child process. Never returns. */
static void child_exec(const command *cmd, int in_fd, int out_fd) {
    /* dup2 first, then close the originals: a descriptor left open in a child
     * keeps a pipe's write end alive, and the reader never sees EOF. */
    if (in_fd != -1) {
        if (dup2(in_fd, STDIN_FILENO) < 0) _exit(1);
        close(in_fd);
    }
    if (out_fd != -1) {
        if (dup2(out_fd, STDOUT_FILENO) < 0) _exit(1);
        close(out_fd);
    }
    if (apply_redirects(cmd) != 0) _exit(1);

    /* A child must die to Ctrl-C like any other process; the shell itself
     * ignores the signal so it can keep running. */
    signal(SIGINT, SIG_DFL);

    /* A builtin in a pipeline runs here, in the child, not in the shell. That
     * is what a real shell does: `cd /tmp | cat` must not change the shell's
     * directory, and `help | grep` still has to work. */
    builtin_fn fn = find_builtin(cmd->argv[0]);
    if (fn != NULL) {
        int status = fn((command *)cmd);
        fflush(stdout);
        _exit(status);
    }

    char path[4096];
    int found = resolve_command(cmd->argv[0], path, sizeof(path));
    if (found == -1) {
        fprintf(stderr, "minish: %s: command not found\n", cmd->argv[0]);
        _exit(127);
    }
    if (found == -2) {
        fprintf(stderr, "minish: %s: permission denied\n", cmd->argv[0]);
        _exit(126);
    }

    execv(path, cmd->argv);
    fprintf(stderr, "minish: %s: %s\n", cmd->argv[0], strerror(errno));
    _exit(126);
}

/* Runs one parsed line. Returns the exit status to remember. */
static int run_pipeline(pipeline *p) {
    if (p->ncmds == 0) return last_status;
    if (p->ncmds == 1 && p->cmds[0].argc == 0) return last_status;

    /* A builtin has to run in the shell's own process, or `cd` would only
     * change the child's directory. That is only safe when nothing else is
     * going on: no pipe, no background, no redirect that would need dup2 on
     * our own descriptors. Otherwise it is forked like any other command. */
    if (p->ncmds == 1 && !p->background) {
        command *c = &p->cmds[0];
        builtin_fn fn = find_builtin(c->argv[0]);
        if (fn != NULL && c->in_file == NULL && c->out_file == NULL) {
            return fn(c);
        }
    }

    int prev_read = -1;
    pid_t pids[MAX_CMDS];

    for (int i = 0; i < p->ncmds; i++) {
        command *c = &p->cmds[i];
        int pipefd[2] = {-1, -1};
        int last = (i == p->ncmds - 1);

        if (!last && pipe(pipefd) != 0) {
            fprintf(stderr, "minish: pipe: %s\n", strerror(errno));
            if (prev_read != -1) close(prev_read);
            return 1;
        }

        /* Flush before forking. A child inherits the parent's stdio buffer, so
         * anything the shell printed but has not flushed yet is duplicated into
         * the child, and if that child redirects stdout the text lands in the
         * wrong place. This is not theoretical: before this line, `pwd` output
         * that was still buffered got flushed by the next pipeline's first
         * child into that child's pipe, came out of `tr a-z A-Z` in capitals,
         * and appeared above the line it belonged to. */
        fflush(stdout);
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "minish: fork: %s\n", strerror(errno));
            if (prev_read != -1) close(prev_read);
            if (!last) {
                close(pipefd[0]);
                close(pipefd[1]);
            }
            return 1;
        }
        if (pid == 0) {
            /* The child inherits the parent's copy of the pipe; child_exec
             * closes whichever ends it does not turn into stdin or stdout. */
            child_exec(c, prev_read, last ? -1 : pipefd[1]);
        }

        pids[i] = pid;
        if (prev_read != -1) close(prev_read);
        if (!last) {
            close(pipefd[1]);
            prev_read = pipefd[0];
        }
    }

    if (p->background) {
        printf("[%d] %d\n", ++job_number, (int)pids[p->ncmds - 1]);
        fflush(stdout);
        /* Do not wait: the point of & is to keep the prompt. The child is
         * reparented to init when the shell exits, which is what a real shell
         * with no job control also does. */
        return 0;
    }

    int status = 0;
    for (int i = 0; i < p->ncmds; i++) {
        int st = 0;
        while (waitpid(pids[i], &st, 0) < 0 && errno == EINTR) {
            /* retry: a signal arriving mid-wait is not a failure */
        }
        /* The pipeline's status is the last command's, as in POSIX shells. */
        if (i == p->ncmds - 1) {
            status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
        }
    }
    return status;
}

/* --- main loop ----------------------------------------------------------- */

static void handle_sigint(int sig) {
    /* The interactive shell ignores Ctrl-C; the foreground child receives it
     * and dies, and the shell prints a fresh prompt. */
    (void)sig;
    ssize_t ignored = write(STDOUT_FILENO, "\n", 1);
    (void)ignored;
}

static int run_line(const char *line) {
    pipeline p;
    const char *err = NULL;
    if (parse_line(line, &p, &err) != 0) {
        fprintf(stderr, "minish: %s\n", err != NULL ? err : "syntax error");
        return 2;
    }
    int status = run_pipeline(&p);
    pipeline_free(&p);
    return status;
}

int main(int argc, char **argv) {
    signal(SIGINT, handle_sigint);

    /* -c runs one command and exits, which is what makes the shell testable
     * from a script and what other programs use to call a shell. */
    if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
        char *line = strdup(argv[2]);
        if (line == NULL) {
            fprintf(stderr, "minish: out of memory\n");
            return 1;
        }
        int status = run_line(line);
        free(line);
        return status;
    }
    if (argc >= 2) {
        fprintf(stderr, "usage: %s [-c \"command line\"]\n", argv[0]);
        return 2;
    }

    int interactive = isatty(STDIN_FILENO);
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;

    if (interactive) printf("minish %s (type help, exit to leave)\n", MINISH_VERSION);

    for (;;) {
        if (interactive) {
            printf("minish> ");
            fflush(stdout);
        }
        len = getline(&line, &cap, stdin);
        if (len < 0) {
            if (interactive) putchar('\n');
            break;
        }
        if (len > 0 && line[len - 1] == '\n') line[len - 1] = '\0';

        /* Parse once, then decide. A shell that parses the same line twice has
         * two places to keep in step, and the second parse sees whatever the
         * first one left behind. exit is handled here rather than as a builtin
         * so it can end the loop and return a status to the caller. */
        pipeline p;
        const char *err = NULL;
        if (parse_line(line, &p, &err) != 0) {
            fprintf(stderr, "minish: %s\n", err != NULL ? err : "syntax error");
            last_status = 2;
            continue;
        }
        if (p.ncmds == 1 && p.cmds[0].argc >= 1 && strcmp(p.cmds[0].argv[0], "exit") == 0) {
            if (p.cmds[0].argc == 2) last_status = atoi(p.cmds[0].argv[1]);
            pipeline_free(&p);
            break;
        }
        last_status = run_pipeline(&p);
        pipeline_free(&p);
    }

    free(line);
    return last_status;
}
