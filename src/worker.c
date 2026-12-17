/* worker.c - runs jobs sent by the server.
 * Usage: ./worker <server-host> <server-port> [K]
 *
 * Protocol (one line per message, '\n' at the end):
 *   worker -> server:  HELLO <K>
 *   server -> worker:  JOB <id> <timeout-seconds> <command...>
 *   server -> worker:  CANCEL <id>
 *   worker -> server:  REPORT <id> <KIND> <num> <len>\n  followed by <len> bytes of output
 *        KIND = DONE (num = exit code) | TIMEOUT | CANCELLED | SIGNAL (num = signal)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>

#define MAXJOBS 64
#define OUTCAP  (1 << 20)          /* keep at most 1 MiB of output per job */

enum { R_NONE, R_TIMEOUT, R_CANCEL, R_SHUTDOWN };

struct job {
    int    used;
    char   id[32];
    pid_t  pid;                    /* also the process group id */
    int    fd;                     /* read end of the output pipe */
    double deadline;               /* when the timeout fires */
    int    reason;                 /* WHY we killed it (waitpid cannot tell us) */
    char  *buf;
    size_t len;
};

static struct job jobs[MAXJOBS];
static int K = 1, nactive = 0, sock = -1, selfpipe[2];

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* signal handler: only writes one byte to a pipe, the main loop does the work */
static void on_signal(int s)
{
    int e = errno;
    char c = (s == SIGCHLD) ? 'C' : 'T';
    (void)!write(selfpipe[1], &c, 1);
    errno = e;
}

static int send_all(const char *p, size_t n)
{
    while (n > 0) {
        ssize_t w = send(sock, p, n, MSG_NOSIGNAL);   /* no SIGPIPE if server is gone */
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= w;
    }
    return 0;
}

/* ---------- finishing a job: the honest exit status ---------- */
static void finish(struct job *j, int st)
{
    const char *kind;
    int num = 0;

    if (WIFSIGNALED(st)) {
        if (j->reason == R_TIMEOUT)      kind = "TIMEOUT";     /* killed by us, timer */
        else if (j->reason == R_CANCEL)  kind = "CANCELLED";   /* killed by us, cancel */
        else { kind = "SIGNAL"; num = WTERMSIG(st); }          /* anything else (SIGKILL on shutdown = 9) */
    } else {
        kind = "DONE";
        num = WEXITSTATUS(st);
    }

    char head[128];
    int n = snprintf(head, sizeof head, "REPORT %s %s %d %zu\n", j->id, kind, num, j->len);
    if (sock >= 0) {                       /* best effort: never hang here */
        send_all(head, n);
        send_all(j->buf, j->len);
    }
    fprintf(stderr, "worker: job %s finished: %s %d (%zu bytes)\n", j->id, kind, num, j->len);
    close(j->fd);
    free(j->buf);
    j->used = 0;
    nactive--;
}

static void drain(struct job *j)           /* read what is in the pipe right now */
{
    char tmp[4096];
    ssize_t r;
    while ((r = read(j->fd, tmp, sizeof tmp)) > 0) {
        size_t room = OUTCAP - j->len;
        size_t take = (size_t)r < room ? (size_t)r : room;   /* beyond the cap: read and drop */
        memcpy(j->buf + j->len, tmp, take);
        j->len += take;
    }
}

static void reap_children(void)            /* every child is reaped here: no zombies */
{
    for (int i = 0; i < MAXJOBS; i++) {
        struct job *j = &jobs[i];
        int st;
        if (j->used && waitpid(j->pid, &st, WNOHANG) == j->pid) {
            drain(j);                      /* pipe is non-blocking: gets all that is left */
            finish(j, st);
        }
    }
}

static void kill_job(struct job *j, int reason)
{
    if (j->reason == R_NONE)
        j->reason = reason;                /* remember WHY, before the kill */
    kill(-j->pid, SIGKILL);                /* minus: the whole process group */
}

/* ---------- starting a job: the only place that calls fork ---------- */
static void run_job(const char *id, int timeout, const char *cmd)
{
    struct job *j = NULL;
    for (int i = 0; i < MAXJOBS; i++)
        if (!jobs[i].used) { j = &jobs[i]; break; }
    if (!j || nactive >= K) {
        fprintf(stderr, "worker: no free slot for %s, ignored\n", id);
        return;
    }

    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) { perror("pipe2"); return; }

    pid_t pid = fork();
    if (pid < 0) { perror("fork"); close(p[0]); close(p[1]); return; }
    if (pid == 0) {                        /* ---- child ---- */
        setpgid(0, 0);                     /* own process group */
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) dup2(nul, 0);
        dup2(p[1], 1);                     /* stdout and stderr into the SAME pipe */
        dup2(p[1], 2);                     /* (dup2 clears O_CLOEXEC on 1 and 2) */
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    /* ---- parent ---- */
    close(p[1]);                           /* the parent never writes into the pipe */
    setpgid(pid, pid);                     /* also here, to avoid a race */
    fcntl(p[0], F_SETFL, O_NONBLOCK);

    memset(j, 0, sizeof *j);
    j->used = 1;
    snprintf(j->id, sizeof j->id, "%s", id);
    j->pid = pid;
    j->fd = p[0];
    j->deadline = now() + timeout;         /* the timer starts with the job */
    j->buf = malloc(OUTCAP);
    nactive++;
    fprintf(stderr, "worker: job %s started, pid %d, timeout %ds\n", id, (int)pid, timeout);
}

static void cancel_job(const char *id)
{
    for (int i = 0; i < MAXJOBS; i++)
        if (jobs[i].used && strcmp(jobs[i].id, id) == 0)
            kill_job(&jobs[i], R_CANCEL);
}

/* ---------- clean shutdown: kill, reap, report, exit (< 2 s) ---------- */
static void shutdown_all(void)
{
    for (int i = 0; i < MAXJOBS; i++)
        if (jobs[i].used)
            kill_job(&jobs[i], R_SHUTDOWN);
    double end = now() + 1.5;
    while (nactive > 0 && now() < end) {
        reap_children();
        usleep(10000);
    }
    if (sock >= 0) close(sock);
    fprintf(stderr, "worker: bye\n");
    exit(0);
}

static void handle_line(char *line)
{
    char id[32], cmd[4096];
    int timeout, off = 0;

    if (sscanf(line, "JOB %31s %d %n", id, &timeout, &off) == 2 && off > 0) {
        snprintf(cmd, sizeof cmd, "%s", line + off);
        run_job(id, timeout < 1 ? 1 : timeout, cmd);
    } else if (sscanf(line, "CANCEL %31s", id) == 1) {
        cancel_job(id);
    } else {
        fprintf(stderr, "worker: unknown message: %s\n", line);
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <server-host> <server-port> [K]\n", argv[0]);
        return 2;
    }
    if (argc > 3) K = atoi(argv[3]);
    if (K < 1) K = 1;
    if (K > MAXJOBS) K = MAXJOBS;

    /* connect (the worker connects to the server) */
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *res;
    if (getaddrinfo(argv[1], argv[2], &hints, &res) != 0) {
        fprintf(stderr, "worker: cannot resolve %s\n", argv[1]);
        return 3;
    }
    sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sock < 0 || connect(sock, res->ai_addr, res->ai_addrlen) < 0) {
        fprintf(stderr, "worker: cannot connect to %s:%s\n", argv[1], argv[2]);
        return 3;
    }
    freeaddrinfo(res);
    fcntl(sock, F_SETFD, FD_CLOEXEC);      /* jobs must not inherit the socket */

    if (pipe2(selfpipe, O_CLOEXEC | O_NONBLOCK) < 0) { perror("pipe2"); return 1; }
    struct sigaction sa = { .sa_handler = on_signal };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);

    printf("worker: connected to %s:%s, K=%d\n", argv[1], argv[2], K);
    fflush(stdout);
    char hello[32];
    int hn = snprintf(hello, sizeof hello, "HELLO %d\n", K);
    send_all(hello, hn);

    char inbuf[8192];
    size_t inlen = 0;

    for (;;) {
        struct pollfd pf[2 + MAXJOBS];
        int owner[2 + MAXJOBS], np = 0;
        pf[np].fd = sock;        pf[np].events = POLLIN; owner[np++] = -1;
        pf[np].fd = selfpipe[0]; pf[np].events = POLLIN; owner[np++] = -1;

        double soonest = -1;
        for (int i = 0; i < MAXJOBS; i++) {
            if (!jobs[i].used) continue;
            pf[np].fd = jobs[i].fd; pf[np].events = POLLIN; owner[np++] = i;
            if (jobs[i].reason == R_NONE && (soonest < 0 || jobs[i].deadline < soonest))
                soonest = jobs[i].deadline;
        }
        int ms = -1;
        if (soonest >= 0) {
            double d = (soonest - now()) * 1000.0;
            ms = d < 0 ? 0 : (int)d + 1;
        }

        int r = poll(pf, np, ms);
        if (r < 0 && errno != EINTR) { perror("poll"); break; }

        /* signals */
        if (r > 0 && (pf[1].revents & POLLIN)) {
            char c, term = 0;
            while (read(selfpipe[0], &c, 1) == 1)
                if (c == 'T') term = 1;
            if (term) shutdown_all();
        }
        /* output of running jobs: keep draining so a chatty job never blocks on a full pipe */
        for (int k = 2; k < np; k++)
            if (r > 0 && (pf[k].revents & POLLIN) && jobs[owner[k]].used)
                drain(&jobs[owner[k]]);

        reap_children();

        /* timeouts */
        double t = now();
        for (int i = 0; i < MAXJOBS; i++)
            if (jobs[i].used && jobs[i].reason == R_NONE && t >= jobs[i].deadline)
                kill_job(&jobs[i], R_TIMEOUT);

        /* messages from the server: read in a loop, one read is not one line */
        if (r > 0 && (pf[0].revents & (POLLIN | POLLHUP))) {
            ssize_t n = read(sock, inbuf + inlen, sizeof inbuf - inlen - 1);
            if (n <= 0) {
                fprintf(stderr, "worker: server closed the connection\n");
                close(sock);
                sock = -1;
                shutdown_all();
            }
            inlen += n;
            char *nl;
            inbuf[inlen] = '\0';
            while ((nl = memchr(inbuf, '\n', inlen)) != NULL) {
                *nl = '\0';
                handle_line(inbuf);
                size_t used = (nl - inbuf) + 1;
                memmove(inbuf, inbuf + used, inlen - used);
                inlen -= used;
            }
            if (inlen >= sizeof inbuf - 1) inlen = 0;   /* absurdly long line: drop it */
        }
    }
    return 1;
}
