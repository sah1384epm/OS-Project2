#include <cstdio>
#include <cstring>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

int main() {
    alarm(20);
    int fd[2];
    if (pipe(fd) < 0) return 1;
    pid_t pid = fork();
    if (pid == 0) {
        close(fd[1]);
        char buf[64];
        int idle = 0;
        for (;;) {
            struct pollfd p = {fd[0], POLLIN, 0};
            int r = poll(&p, 1, 700);
            if (r == 0) {
                std::printf("child : %d x 0.7s without data and without EOF\n", ++idle);
                std::fflush(stdout);
                continue;
            }
            ssize_t n = read(fd[0], buf, sizeof buf);
            if (n == 0) { std::printf("child : EOF received\n"); std::fflush(stdout); break; }
            std::printf("child : got %zd bytes\n", n);
            std::fflush(stdout);
        }
        _exit(0);
    }
    close(fd[0]);
    const char* msg = "hello";
    if (write(fd[1], msg, std::strlen(msg)) < 0) return 1;
    std::printf("parent: wrote data, write end STILL OPEN, sleeping 3s\n");
    std::fflush(stdout);
    sleep(3);
    std::printf("parent: closing write end now\n");
    std::fflush(stdout);
    close(fd[1]);
    waitpid(pid, nullptr, 0);
    return 0;
}
