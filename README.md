# xish — eXcellent Interprocess Communication Shell

A Unix shell built from scratch in C, supporting foreground and background process execution, multi-stage pipelines, signal handling, variable substitution, and glob expansion.

---

## Features

- **Foreground process execution** — fork/exec/wait with exit status reporting (success, failure, or crash)
- **Background jobs** — run processes with `&`, tracked in a job table with automatic reaping
- **Multi-stage pipelines** — arbitrary pipe chains (e.g. `cat file | grep foo | sort | more`) using `pipe(2)` and `dup(2)`
- **Signal handling** — `SIGINT` (^C) relays to all active child processes, reaps them, and exits cleanly
- **Variable substitution** — assign and expand shell variables using `VAR=value` and `${VAR}` syntax
- **Glob expansion** — full POSIX wildcard matching via `glob(3)`
- **Built-in commands** — `cd`, `pwd`, `exit`, and `intr` (interrupt all background jobs)
- **Script mode** — accepts input from a file or stdin, enabling scripted automation

---

## Requirements

- GCC or compatible C compiler
- Linux environment

---

## Build

```bash
make
```

To clean and rebuild:

```bash
make clean && make
```

---

## Usage

**Interactive mode:**
```bash
./xish
```

**Run a script file:**
```bash
./xish script.cmd
```

**Redirect output to a file:**
```bash
./xish -o output.txt script.cmd
```

**Verbose mode:**
```bash
./xish -v
```

---

## Example Session

```bash
(xish) % A=Apples
(xish) % echo ${A}
Apples
Child(12345) exited -- success (0)

(xish) % ls -1 /usr/include/*.h | grep std | more
...
Child(12346) exited -- success (0)
Child(12347) exited -- success (0)
Child(12348) exited -- success (0)

(xish) % slowcommand -w 10 &
Job 1 started (PID 12349)

(xish) % intr
```

---

## Project Structure

```
xish/
├── xish_main.c          Entry point, argument parsing (-o, -v flags)
├── xish_run.c           Core shell loop, job table, pipeline execution, signal handling
├── xish_tokenize.c      Line tokenizer — splits input on whitespace and operators
├── xish_run.h           Constants (MAXTOKENS, LINEBUFFERSIZE, PROMPT_STRING)
├── xish_tokenize.h      Tokenizer interface
├── Makefile
└── tests/
    ├── test1.cmd        Foreground process execution
    ├── test1.expected
    ├── test2.cmd        Background jobs
    ├── test2.expected
    ├── ...
    └── runtests         Test runner script (PASS/FAIL output)
```

---

## Design Notes

**Process execution** — Each command is run by calling `fork(2)` to create a child, `execvp(3)` to execute the program, and `waitpid(2)` to reap it. Exit status is checked with `WIFEXITED` and `WIFSIGNALED` to distinguish normal exits from crashes.

**Job table** — Background processes are tracked in a fixed-size job table (up to 128 jobs). Each entry stores the job ID, PID, and active status. Background children are reaped non-blocking with `waitpid(-1, &status, WNOHANG)` before each new prompt.

**Pipelines** — Pipeline stages are detected by splitting the token array on `|` tokens. One pipe pair is created per stage boundary using `pipe(2)`. Each child process closes stdin or stdout and replaces it with the appropriate pipe end using `close(0); dup(pipe_fd)`, matching the pattern from the course `pipeToMore` example. All pipe file descriptors are closed in the parent after forking all stages.

**Signal handling** — `SIGINT` is caught with `signal(2)` and sets a `volatile sig_atomic_t` flag. The main loop checks this flag after each command. On interrupt, the shell iterates the job table, sends `SIGINT` to each active PID with `kill(2)`, reaps children, prints a summary, and exits with status 2.

**Variable substitution** — Lines containing `=` are treated as assignments. Lines containing `${VAR}` have substitutions expanded before tokenization. Missing braces or undefined variables are reported as errors.

---

## Known Limitations

- Background pipelines are not supported (single background commands only)
- I/O redirection (`<`, `>`) is not implemented
- Quotes are ignored per assignment spec

---

## Acknowledgement

The tokenizer (`xish_tokenize.c`) and starter `xish.c` structure were provided as course material for CIS*3050. All process management, job control, pipeline execution, signal handling, variable substitution, and glob expansion were written from scratch.
