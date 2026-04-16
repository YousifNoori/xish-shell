#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>

#include "xish_run.h"
#include "xish_tokenize.h"

/* ---------------- Job table (single-PID jobs for 2.2/2.3) ---------------- */

#define MAXJOBS 128

typedef struct {
    int   id;        /* Job ID */
    pid_t pid;       /* PID tracked */
    int   active;    /* 1 while running */
    char  cmd[256];  /* optional pretty string */
} Job;

static Job jobs[MAXJOBS];
static int next_job_id = 1;

static Job* find_job_by_pid(pid_t pid) {
    for (int i = 0; i < MAXJOBS; i++) {
        if (jobs[i].active && jobs[i].pid == pid) return &jobs[i];
    }
    return NULL;
}

static Job* add_job(pid_t pid, const char *cmd) {
    for (int i = 0; i < MAXJOBS; i++) {
        if (!jobs[i].active) {
            jobs[i].id = next_job_id++;
            jobs[i].pid = pid;
            jobs[i].active = 1;
            jobs[i].cmd[0] = '\0';
            if (cmd && *cmd) {
                strncpy(jobs[i].cmd, cmd, sizeof(jobs[i].cmd) - 1);
                jobs[i].cmd[sizeof(jobs[i].cmd) - 1] = '\0';
            }
            return &jobs[i];
        }
    }
    return NULL;
}

/* ---------------- Printing completion lines (2.1 style) ---------------- */

static void print_exit_line(FILE *ofp, pid_t pid, int status) {
    if (WIFSIGNALED(status)) {
        fprintf(ofp, "Child(%ld) crashed\n", (long)pid);
    } else if (WIFEXITED(status)) {
        int code = WEXITSTATUS(status);
        if (code == 0) {
            fprintf(ofp, "Child(%ld) exited -- success (%d)\n", (long)pid, code);
        } else {
            fprintf(ofp, "Child(%ld) exited -- failure (%d)\n", (long)pid, code);
        }
    } else {
        fprintf(ofp, "Child(%ld) crashed\n", (long)pid);
    }
    fflush(ofp);
}

/* Reap any finished children (background + very short-lived ones) */
static void check_background_jobs(FILE *ofp, FILE *pfp, FILE *ifp) {
    int status; pid_t pid; int reaped_any = 0;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        Job *j = find_job_by_pid(pid);
        if (j) j->active = 0;
        print_exit_line(ofp, pid, status);
        reaped_any = 1;
    }
    if (reaped_any && isatty(fileno(ifp))) {
        fputs(PROMPT_STRING, pfp);
        fflush(pfp);
    }
}

/* ---------------- SIGINT handling per 2.4 (signal + kill + wait) ---------------- */

static volatile sig_atomic_t sigint_requested = 0;
static void on_sigint(int signo) { (void)signo; sigint_requested = 1; }

/* Relay SIGINT to all active jobs, reap them, print exits, return number signalled */
static int relay_sigint_and_reap(FILE *ofp) {
    int sent = 0;

    /* 1) relay SIGINT to each active child, printing PIDs */
    for (int i = 0; i < MAXJOBS; i++) {
        if (jobs[i].active) {
            fprintf(ofp, "Sending SIGINT to PID %ld\n", (long)jobs[i].pid);
            (void)kill(jobs[i].pid, SIGINT);
            sent++;
        }
    }
    fflush(ofp);

    /* 2) reap any that have now exited */
    int status; pid_t p;
    while ((p = waitpid(-1, &status, WNOHANG)) > 0) {
        Job *j = find_job_by_pid(p);
        if (j) j->active = 0;
        print_exit_line(ofp, p, status);
    }

    return sent;
}

/* ---------------- Prompt ---------------- */

static void prompt(FILE *pfp, FILE *ifp) {
    if (isatty(fileno(ifp))) {
        fputs(PROMPT_STRING, pfp);
        fflush(pfp);
    }
}

/* ---------------- Core executor ---------------- */

int execFullCommandLine(FILE *ofp, char ** const tokens, int nTokens, int verbosity)
{
    if (verbosity > 0) {
        fprintf(stderr, " + ");
        fprintfTokens(stderr, tokens, 1);
    }
    if (tokens[0] == NULL) return 0;

    /* detect trailing & (background allowed only for single command in 2.2) */
    int bg = 0;
    int end = 0;
    for (end = 0; tokens[end] != NULL; end++) { /* find end */ }
    if (end > 0 && strcmp(tokens[end - 1], "&") == 0) {
        bg = 1;
        tokens[end - 1] = NULL;
        nTokens--;
        if (tokens[0] == NULL) return 0;
    }

    /* split on | into commands (2.3) */
    int cmdStart[512]; int nCmds = 1; cmdStart[0] = 0;
    for (int i = 0; tokens[i] != NULL; i++) {
        if (strcmp(tokens[i], "|") == 0) {
            tokens[i] = NULL;              /* terminate argv for this stage */
            cmdStart[nCmds++] = i + 1;     /* next stage starts here */
        } else if (!strcmp(tokens[i], "<") || !strcmp(tokens[i], ">")) {
            /* redirection not required here; report not implemented */
            fprintf(stderr, "not implemented yet: '%s'\n", tokens[i]);
            return -1;
        }
    }
    if (bg && nCmds > 1) {
        fprintf(stderr, "2.3: background pipelines not supported yet\n");
        return -1;
    }

    /* ----- single command: 2.1/2.2 path ----- */
    if (nCmds == 1) {
        char cmdline[256] = {0};
        tokensToString(cmdline, sizeof(cmdline), tokens, 0);

        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "fork failed: %s\n", strerror(errno));
            return -1;
        }
        if (pid == 0) {
            /* child: execute */
            execvp(tokens[0], tokens);
            fprintf(stderr, "%s: %s\n", tokens[0], strerror(errno));
            _exit(127);
        }

        /* parent: track job */
        (void)add_job(pid, cmdline);

        if (!bg) {
            int status = 0;
            pid_t w = waitpid(pid, &status, 0);
            if (w < 0) {
                if (errno == EINTR) return 0; /* loop will catch SIGINT */
                fprintf(stderr, "waitpid failed: %s\n", strerror(errno));
                return -1;
            }
            Job *j = find_job_by_pid(pid);
            if (j) j->active = 0;
            print_exit_line(ofp, pid, status);
        } else {
            Job *j = find_job_by_pid(pid);
            if (j) fprintf(ofp, "Job %d started (PID %ld)\n", j->id, (long)pid);
            else   fprintf(ofp, "Job started (PID %ld)\n", (long)pid);
            fflush(ofp);
        }
        return 0;
    }

    /* ----- pipeline (foreground only) 2.3, using pipe(2) + dup(2) ----- */
    int nPipes = nCmds - 1;
    int pipes[512][2];
    for (int i = 0; i < nPipes; i++) {
        if (pipe(pipes[i]) < 0) {
            fprintf(stderr, "pipe failed: %s\n", strerror(errno));
            for (int k = 0; k < i; k++) { close(pipes[k][0]); close(pipes[k][1]); }
            return -1;
        }
    }

    pid_t pids[512];
    for (int i = 0; i < nCmds; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "fork failed: %s\n", strerror(errno));
            for (int k = 0; k < nPipes; k++) { close(pipes[k][0]); close(pipes[k][1]); }
            return -1;
        }
        if (pid == 0) {
            /* child i: wire stdin/stdout using close+dup like pipeToMore-UNIX.c */
            if (i > 0) {           /* stdin <- previous pipe read end */
                close(0);
                dup(pipes[i-1][0]);
            }
            if (i < nCmds - 1) {   /* stdout -> next pipe write end */
                close(1);
                dup(pipes[i][1]);
            }
            /* close all pipe fds in the child */
            for (int k = 0; k < nPipes; k++) { close(pipes[k][0]); close(pipes[k][1]); }

            char **argvi = &tokens[cmdStart[i]];
            if (argvi[0] == NULL) _exit(127);
            execvp(argvi[0], argvi);
            fprintf(stderr, "%s: %s\n", argvi[0], strerror(errno));
            _exit(127);
        } else {
            /* parent: remember pid as a job too (so 2.4 can relay to all stages) */
            pids[i] = pid;
            (void)add_job(pid, NULL);
        }
    }

    /* parent: close all pipe fds */
    for (int k = 0; k < nPipes; k++) { close(pipes[k][0]); close(pipes[k][1]); }

    /* wait each stage and print exit line */
    for (int i = 0; i < nCmds; i++) {
        int status = 0;
        pid_t w = waitpid(pids[i], &status, 0);
        if (w < 0) {
            if (errno == EINTR) { /* loop will handle SIGINT printing/exit */
                continue;
            }
            fprintf(stderr, "waitpid failed: %s\n", strerror(errno));
            continue;
        }
        Job *j = find_job_by_pid(pids[i]);
        if (j) j->active = 0;
        print_exit_line(ofp, pids[i], status);
    }

    return 0;
}

/* ---------------- Driver loop ---------------- */

int runScript(FILE *ofp, FILE *pfp, FILE *ifp, const char *filename, int verbosity)
{
    char linebuf[8192];
    char *tokens[MAXTOKENS];
    int lineNo = 1;
    int nTokens, executeStatus = 0;

    fprintf(stderr, "SHELL PID %ld\n", (long)getpid());

    /* install 2.4 handler with signal(2) (per assignment) */
    signal(SIGINT, on_sigint);

    prompt(pfp, ifp);
    while ((nTokens = parseLine(ifp,
                                tokens, MAXTOKENS,
                                linebuf, sizeof(linebuf),
                                verbosity - 3)) > 0) {
        lineNo++;

        /* if ^C pressed, relay, print summary, and exit(2) */
        if (sigint_requested) {
            int n = relay_sigint_and_reap(ofp);
            fprintf(ofp, "Interrupt received and relayed to %d children.\n", n);
            fprintf(ofp, "Exiting because of interrupt.\n");
            exit(2);
        }

        /* reap anything that finished */
        check_background_jobs(ofp, pfp, ifp);

        if (nTokens > 0) {
            executeStatus = execFullCommandLine(ofp, tokens, nTokens, verbosity);
            if (executeStatus < 0) {
                fprintf(stderr, "Failure executing '%s' line %d:\n    ",
                        filename, lineNo);
                fprintfTokens(stderr, tokens, 1);
                return executeStatus;
            }
        }

        /* reap very short-lived kids */
        check_background_jobs(ofp, pfp, ifp);

        prompt(pfp, ifp);
    }

    /* one last sweep */
    check_background_jobs(ofp, pfp, ifp);

    /* if ^C was pressed while idle at end, follow spec and exit(2) */
    if (sigint_requested) {
        int n = relay_sigint_and_reap(ofp);
        fprintf(ofp, "Interrupt received and relayed to %d children.\n", n);
        fprintf(ofp, "Exiting because of interrupt.\n");
        exit(2);
    }

    return 0;
}

/* ---------------- Script file wrapper ---------------- */

int runScriptFile(FILE *ofp, FILE *pfp, const char *filename, int verbosity)
{
    FILE *ifp;
    int status;

    ifp = fopen(filename, "r");
    if (ifp == NULL) {
        fprintf(stderr, "Cannot open input script '%s' : %s\n",
                filename, strerror(errno));
        return -1;
    }

    status = runScript(ofp, pfp, ifp, filename, verbosity);
    fclose(ifp);
    return status;
}
