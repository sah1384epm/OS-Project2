#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

static const size_t kBytes = 512 * 1024;

static pid_t start_child(int* rfd) {
    int fd[2];
    if (pipe(fd) < 0) _exit(1);
    pid_t pid = fork();
    if (pid == 0) {
        close(fd[0]);
        std::vector<char> data(kBytes, 'x');
        size_t off = 0;
        while (off < data.size()) {
            ssize_t w = write(fd[1], data.data() + off, data.size() - off);
            if (w <= 0) _exit(1);
            off += static_cast<size_t>(w);
        }
        _exit(0);
    }
    close(fd[1]);
    *rfd = fd[0];
    return pid;
}

static size_t drain(int fd) {
    char buf[8192];
    size_t total = 0;
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) total += static_cast<size_t>(n);
    return total;
}

int main() {
    alarm(20);
    int rfd;
    pid_t pid = start_child(&rfd);
    int status = 0;
    pid_t r = 0;
    for (int i = 0; i < 20 && r == 0; ++i) {
        r = waitpid(pid, &status, WNOHANG);
        if (r == 0) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (r == 0) std::printf("A: waitpid before draining: child NOT finished after 1s (blocked in write)\n");
    else std::printf("A: child finished early (unexpected)\n");
    size_t got = drain(rfd);
    close(rfd);
    waitpid(pid, &status, 0);
    std::printf("A: after draining %zu bytes the child exited with %d\n", got, WEXITSTATUS(status));

    pid = start_child(&rfd);
    got = drain(rfd);
    close(rfd);
    waitpid(pid, &status, 0);
    std::printf("B: drain first (%zu bytes) then waitpid: exit %d, no hang\n", got, WEXITSTATUS(status));
    return 0;
}
