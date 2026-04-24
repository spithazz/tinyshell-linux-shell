#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define MAXLINE 1024
#define MAXARGS 128
#define MAXJOBS 64

typedef enum { ST_FG = 1, ST_BG = 2, ST_STOP = 3 } job_state_t;

typedef struct {
    int jid;
    pid_t pgid;
    job_state_t state;
    char cmdline[MAXLINE];
} job_t;

static job_t jobs[MAXJOBS];
static int next_jid = 1;

static int shell_terminal;
static pid_t shell_pgid;

static void die(const char *msg) {
    perror(msg);
    exit(1);
}

static void jobs_init(void) {
    memset(jobs, 0, sizeof(jobs));
    next_jid = 1;
}

static int job_index_by_pgid(pid_t pgid) {
    for (int i = 0; i < MAXJOBS; i++) if (jobs[i].pgid == pgid) return i;
    return -1;
}

static int job_index_by_jid(int jid) {
    for (int i = 0; i < MAXJOBS; i++) if (jobs[i].pgid != 0 && jobs[i].jid == jid) return i;
    return -1;
}

static pid_t fg_pgid(void) {
    for (int i = 0; i < MAXJOBS; i++) if (jobs[i].pgid != 0 && jobs[i].state == ST_FG) return jobs[i].pgid;
    return 0;
}

static int add_job(pid_t pgid, job_state_t st, const char *cmdline) {
    for (int i = 0; i < MAXJOBS; i++) {
        if (jobs[i].pgid == 0) {
            jobs[i].pgid = pgid;
            jobs[i].state = st;
            jobs[i].jid = next_jid++;
            if (next_jid > 9999) next_jid = 1;
            snprintf(jobs[i].cmdline, sizeof(jobs[i].cmdline), "%s", cmdline ? cmdline : "");
            return jobs[i].jid;
        }
    }
    return -1;
}

static void delete_job_idx(int idx) {
    if (idx < 0 || idx >= MAXJOBS) return;
    jobs[idx].jid = 0;
    jobs[idx].pgid = 0;
    jobs[idx].state = 0;
    jobs[idx].cmdline[0] = '\0';
}

static void print_jobs(void) {
    for (int i = 0; i < MAXJOBS; i++) {
        if (jobs[i].pgid == 0) continue;
        const char *st = (jobs[i].state == ST_BG) ? "Running" :
                         (jobs[i].state == ST_STOP) ? "Stopped" : "Foreground";
        printf("[%d] %d %s  %s\n", jobs[i].jid, (int)jobs[i].pgid, st, jobs[i].cmdline);
    }
}

/* minimal parser: split by whitespace, detect trailing & */
static int parse_line(char *line, char **argv, int *bg) {
    *bg = 0;
    int argc = 0;

    /* strip newline */
    size_t n = strlen(line);
    if (n && line[n-1] == '\n') line[n-1] = '\0';

    char *tok = strtok(line, " \t");
    while (tok && argc < MAXARGS - 1) {
        argv[argc++] = tok;
        tok = strtok(NULL, " \t");
    }
    argv[argc] = NULL;

    if (argc == 0) return 0;

    if (strcmp(argv[argc-1], "&") == 0) {
        *bg = 1;
        argv[argc-1] = NULL;
    }
    return 1;
}

static int parse_jid_arg(const char *s) {
    if (!s || s[0] != '%') return -1;
    s++;
    if (!*s) return -1;
    for (const char *p = s; *p; p++) if (!isdigit((unsigned char)*p)) return -1;
    return atoi(s);
}

static void wait_fg(pid_t pgid) {
    int status;

    while (fg_pgid() == pgid) {
        pid_t pid = waitpid(-pgid, &status, WUNTRACED);
        if (pid < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int idx = job_index_by_pgid(pgid);
        if (idx < 0) break;

        if (WIFSTOPPED(status)) {
            jobs[idx].state = ST_STOP;
            printf("[%d]+ Stopped  %s\n", jobs[idx].jid, jobs[idx].cmdline);
            break;
        }
        if (WIFSIGNALED(status) || WIFEXITED(status)) {
            delete_job_idx(idx);
            break;
        }
    }
}

/* SIGCHLD: reap bg jobs and update STOP/CONT */
static void sigchld_handler(int sig) {
    (void)sig;
    int old = errno;

    while (1) {
        int status;
        pid_t pid = waitpid(-1, &status, WNOHANG | WUNTRACED | WCONTINUED);
        if (pid <= 0) break;

        pid_t pg = getpgid(pid);
        int idx = job_index_by_pgid(pg);
        if (idx < 0) continue;

        if (WIFSTOPPED(status)) {
            jobs[idx].state = ST_STOP;
        } else if (WIFCONTINUED(status)) {
            if (jobs[idx].state == ST_STOP) jobs[idx].state = ST_BG;
        } else if (WIFEXITED(status) || WIFSIGNALED(status)) {
            /* if background, print Done */
            if (jobs[idx].state == ST_BG) {
                printf("[%d]+ Done  %s\n", jobs[idx].jid, jobs[idx].cmdline);
                fflush(stdout);
            }
            delete_job_idx(idx);
        }
    }

    errno = old;
}

static void init_shell(void) {
    shell_terminal = STDIN_FILENO;
    shell_pgid = getpid();

    /* shell in its own pgrp */
    if (setpgid(shell_pgid, shell_pgid) < 0) {
        /* ok if already */
    }
    tcsetpgrp(shell_terminal, shell_pgid);

    /* ignore interactive signals in shell */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTSTP, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sigaction(SIGTTIN, &sa, NULL);
    sigaction(SIGTTOU, &sa, NULL);

    /* SIGCHLD handler */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigchld_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);
}

static void do_bg(int jid) {
    int idx = job_index_by_jid(jid);
    if (idx < 0) { printf("bg: no such job %%%d\n", jid); return; }
    pid_t pgid = jobs[idx].pgid;
    kill(-pgid, SIGCONT);
    jobs[idx].state = ST_BG;
    printf("[%d]+ %s &\n", jobs[idx].jid, jobs[idx].cmdline);
}

static void do_fg(int jid) {
    int idx = job_index_by_jid(jid);
    if (idx < 0) { printf("fg: no such job %%%d\n", jid); return; }
    pid_t pgid = jobs[idx].pgid;

    /* give terminal to job */
    tcsetpgrp(shell_terminal, pgid);

    /* continue */
    kill(-pgid, SIGCONT);
    jobs[idx].state = ST_FG;

    wait_fg(pgid);

    /* take terminal back */
    tcsetpgrp(shell_terminal, shell_pgid);
}

static int handle_builtin(char **argv) {
    if (!argv[0]) return 1;

    if (strcmp(argv[0], "exit") == 0) exit(0);

    if (strcmp(argv[0], "jobs") == 0) {
        print_jobs();
        return 1;
    }

    if (strcmp(argv[0], "bg") == 0) {
        if (!argv[1]) { printf("bg: usage bg %%N\n"); return 1; }
        int jid = parse_jid_arg(argv[1]);
        if (jid < 0) { printf("bg: argument must be %%N\n"); return 1; }
        do_bg(jid);
        return 1;
    }

    if (strcmp(argv[0], "fg") == 0) {
        if (!argv[1]) { printf("fg: usage fg %%N\n"); return 1; }
        int jid = parse_jid_arg(argv[1]);
        if (jid < 0) { printf("fg: argument must be %%N\n"); return 1; }
        do_fg(jid);
        return 1;
    }

    return 0;
}

static void run_cmd(const char *cmdline, char **argv, int bg) {
    sigset_t mask, prev;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigprocmask(SIG_BLOCK, &mask, &prev);

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        sigprocmask(SIG_SETMASK, &prev, NULL);
        return;
    }

    if (pid == 0) {
        /* child: new process group */
        setpgid(0, 0);

        /* default signals */
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_DFL;
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTSTP, &sa, NULL);
        sigaction(SIGQUIT, &sa, NULL);
        sigaction(SIGTTIN, &sa, NULL);
        sigaction(SIGTTOU, &sa, NULL);

        /* foreground gets terminal */
        if (!bg) tcsetpgrp(shell_terminal, getpid());

        sigprocmask(SIG_SETMASK, &prev, NULL);

        execvp(argv[0], argv);
        perror("execvp");
        _exit(127);
    }

    /* parent */
    setpgid(pid, pid);

    int jid = add_job(pid, bg ? ST_BG : ST_FG, cmdline);
    sigprocmask(SIG_SETMASK, &prev, NULL);

    if (bg) {
        printf("[%d] %d\n", jid, (int)pid);
        return;
    }

    /* foreground: give terminal + wait */
    tcsetpgrp(shell_terminal, pid);
    wait_fg(pid);
    tcsetpgrp(shell_terminal, shell_pgid);
}

int main(void) {
    init_shell();
    jobs_init();

    char line[MAXLINE];
    char linecopy[MAXLINE];
    char *argv[MAXARGS];

    while (1) {
        printf("TinyShell> ");
        fflush(stdout);

        if (!fgets(line, sizeof(line), stdin)) {
            printf("\n");
            break;
        }

        snprintf(linecopy, sizeof(linecopy), "%s", line);

        int bg = 0;
        if (!parse_line(line, argv, &bg)) continue;

        if (handle_builtin(argv)) continue;

        /* strip trailing newline in cmdline copy */
        size_t n = strlen(linecopy);
        if (n && linecopy[n-1] == '\n') linecopy[n-1] = '\0';

        run_cmd(linecopy, argv, bg);
    }

    return 0;
}
