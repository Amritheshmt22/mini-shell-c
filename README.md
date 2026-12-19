# mini-shell-c

A small Unix shell in C: parse a line, fork and exec, connect pipes with `dup2`,
redirect files, run builtins in the shell's own process, and send a line to the
background. 27 scripted tests, no dependencies, builds with `make`.

The interesting part of a shell is not the command execution, which is one
`execv` call. It is the plumbing: which process owns which file descriptor, when
a descriptor has to be closed, and which work has to happen in the shell itself
because a child cannot change its parent.

## Real session

```
$ make
$ printf 'pwd\ncd /tmp\npwd\necho hello from minish | tr a-z A-Z\necho "two  spaces" kept\necho hello > /tmp/minish-demo.txt\necho world >> /tmp/minish-demo.txt\ncat /tmp/minish-demo.txt\ncat < /tmp/minish-demo.txt | wc -l\nnosuchcommand\nstatus\nexit\n' | ./minish
/home/sandbox/projects/mini-shell-c
/tmp
HELLO FROM MINISH
two  spaces kept
hello
world
2
minish: nosuchcommand: command not found
127
```

Errors, with the exit status each one produces:

```
$ ./minish -c 'echo hi |'
minish: syntax error: trailing |
exit=2

$ ./minish -c 'echo "oops'
minish: syntax error: unterminated quote
exit=2

$ ./minish -c 'cd /nope'
minish: cd: /nope: No such file or directory
exit=1

$ ./minish -c 'echo a && echo b'
minish: && is not supported
exit=2
```

The test suite:

```
$ ./tests/test_shell.sh
...
passed 27, failed 0
```

## What it does

- **Runs commands**: anything on `PATH`, looked up and exec'd in a child process.
- **Pipes**: `a | b | c`, up to 16 commands in one pipeline.
- **Redirection**: `> file`, `>> file`, `< file`, per command.
- **Builtins**: `cd`, `pwd`, `echo`, `status`, `help`, `exit [code]`. They run
  in the shell's own process when the line is just the builtin, and in a child
  when they are part of a pipeline.
- **Background**: a trailing `&` starts the line and returns the prompt, printing
  `[1] <pid>`.
- **Quoting**: double quotes keep spaces, backslash escapes `\"` and `\\`.
- **Comments**: `#` to the end of the line.
- **Exit status**: the pipeline's status is the last command's, `status` prints
  the previous one, and `exit N` sets the shell's.
- **Two modes**: interactive with a prompt when stdin is a terminal, `-c "line"`
  for one command, and a plain loop over stdin when it is a script or a pipe.

## How it works

```
getline ──▶ parse_line ──▶ pipeline { command, command, ... }
                                 │
                    ┌────────────┴────────────┐
              builtin alone?               otherwise
                    │                          │
              run in this process        fork per command
              (cd must persist)          pipe() between them
                                         dup2 the ends into 0/1
                                         apply < and > with dup2
                                         execv
                                         wait (unless &)
```

### Pipes are descriptors, not magic

For each command in a pipeline, the shell creates a pipe, forks, and in the
child replaces stdin with the previous pipe's read end and stdout with this
pipe's write end. The parent then closes both ends of the pipe it just made.

Both halves of that are load-bearing:

- The child must `dup2` **then close the original**. A descriptor left open in
  any process keeps the pipe alive, and the reader never sees EOF, so
  `producer | consumer` hangs.
- The parent must close its copies too. If the shell keeps a write end open, the
  last command in a pipeline waits forever for input that will never end.

### A builtin has to run in the shell, or `cd` is pointless

`cd` changes the working directory of the process that calls it. Run it in a
forked child and the child exits immediately, taking the new directory with it.
So a line that is exactly one builtin runs in the shell itself. Everything else
- a builtin inside a pipeline, a builtin with a redirect - runs in a child, which
is what a real shell does: `cd /tmp | cat` does not move the shell.

### Redirection is `dup2`, applied last

The child wires up its pipe first, then applies `<` and `>`. Because `dup2`
replaces the descriptor, a redirect on the last command of a pipeline wins over
the pipe, which is the behaviour people expect from `echo x | cat > file`.

### Command lookup, and why not `execvp`

`execvpe` reports "not found" and "found but not executable" through `errno`,
and the two need different exit statuses: 127 for not found, 126 for permission
denied. That distinction is worth having, so the shell searches `PATH` itself,
checks `access(X_OK)`, and calls `execv` with the path it resolved.

## Key files

| File | What is inside |
| --- | --- |
| `src/parse.h` | The `command` and `pipeline` structs, and the parser's contract. |
| `src/parse.c` | One-pass tokeniser: words, quotes, `|`, `<`, `>`, `>>`, `&`, comments. |
| `src/shell.c` | Builtins, `PATH` resolution, fork/exec, pipes, redirects, the main loop. |
| `tests/test_shell.sh` | 27 tests: quoting, pipes, redirects, builtins, statuses, error messages, background. |
| `Makefile` | `make`, `make test`, `make clean`, with `-Wall -Wextra -Wpedantic`. |

## How to run

Needs a C compiler and `make`. No dependencies.

```bash
make            # builds ./minish
make test       # runs the 27 scripted tests
./minish        # interactive, prompt "minish> "
./minish -c 'echo hi | tr a-z A-Z'
```

## What I learned

Four bugs, all found by running it rather than by reading it. They are the
substance of this project, so they are written down rather than quietly fixed.

**1. The parser ate its own input.** The first version carved words out of the
line buffer in place, writing a `\0` where each word ended - which is exactly
where the space before the next word was. Every command lost its arguments:
`echo hi` ran `echo` with none, `sleep 0.05 &` ran `sleep` with none. Worse, the
main loop parsed each line twice (once to check for `exit`, once to run it), and
the second parse saw the truncated text. The fix was to allocate each word and
parse once: a shell that parses the same line twice has two places to keep in
step.

**2. Pipes deadlocked because a descriptor stayed open.** The child closed the
pipe's read end *before* `dup2`ing it onto stdin, so `dup2` failed with `EBADF`
and the second command in every pipeline exited with status 1. Correct order is
`dup2` then `close`.

**3. Buffered output escaped into the wrong process.** `pwd` output that was
still sitting in the shell's stdio buffer got duplicated into the next forked
child, flushed there, and sent through that child's pipe - so in a scripted
session the directory came out of `tr a-z A-Z` in capitals and appeared above
the line it belonged to. The fix is one `fflush(stdout)` before every `fork`.
This is the classic fork/stdio trap and I only believed it once I saw
`/HOME/SANDBOX/...` printed where a path in lower case belonged.

**4. `errno` was the wrong way to tell "not found" from "no permission".** The
first version used `execvp` and mapped `ENOENT` to 127, everything else to 126.
A missing command reported `Permission denied` with status 126. Searching `PATH`
explicitly with `access` makes the distinction real, and makes the message
honest.

The general lesson: a shell is a program about ownership. Every bug above is a
process owning a descriptor or a buffer it should not have.

## Limits and next steps

- No job control: `&` detaches, there is no `jobs`, `fg` or `bg`, and no process
  groups, so Ctrl-C reaches the foreground child through the terminal rather
  than through a group.
- No `;`, `&&`, `||`, no globbing, no `$VAR` expansion, no command substitution,
  no here-documents (each is refused by name rather than silently mishandled).
- Single quotes are not special; only double quotes are handled.
- No aliases, no history, no tab completion, no line editing.
- `PATH` is read at exec time, so changing it from inside the shell is not
  supported.
- Next steps: process groups and job control, `;` and `&&` sequencing, globbing,
  and variable expansion with a small environment table.

## AI assistance

Built with an AI pair programmer (Instinct) writing code, tests and this README
alongside me. The design decisions (builtins in-process, resolve-then-execv,
redirect applied after pipes), all four bug fixes above, and running the test
suite and the session transcript were done in the same session. Treat it as
AI-assisted work, not purely hand-written code.
