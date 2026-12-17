/* stub_server.c - a fake server for testing the worker alone.
 * Usage: ./stub_server <port>
 * Accepts ONE worker, copies your stdin to it and everything it says to stdout.
 * Type protocol lines yourself:  JOB T1-1 5 echo hello   /   CANCEL T1-1
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <poll.h>
#include <arpa/inet.h>
#include <sys/socket.h>

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    int ls = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(atoi(argv[1])),
                             .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(ls, (struct sockaddr *)&a, sizeof a) < 0 || listen(ls, 5) < 0) { perror("bind"); return 1; }
    fprintf(stderr, "stub: listening on %s\n", argv[1]);
    int c = accept(ls, NULL, NULL);
    struct pollfd pf[2] = { { 0, POLLIN, 0 }, { c, POLLIN, 0 } };
    int in_open = 1;
    char buf[4096];
    for (;;) {
        pf[0].fd = in_open ? 0 : -1;
        if (poll(pf, 2, -1) < 0) break;
        if (pf[0].revents & POLLIN) {
            ssize_t n = read(0, buf, sizeof buf);
            if (n <= 0) in_open = 0; else (void)!write(c, buf, n);
        }
        if (pf[1].revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(c, buf, sizeof buf);
            if (n <= 0) break;
            (void)!write(1, buf, n);
        }
    }
    return 0;
}
