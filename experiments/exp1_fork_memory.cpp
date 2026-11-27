#include <cstdio>
#include <sys/wait.h>
#include <unistd.h>

int main() {
    int x = 10;
    std::printf("before fork: x=%d (&x=%p)\n", x, static_cast<void*>(&x));
    std::fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        x = 99;
        std::printf("child : x=%d (&x=%p)\n", x, static_cast<void*>(&x));
        std::fflush(stdout);
        _exit(0);
    }
    waitpid(pid, nullptr, 0);
    std::printf("parent: x=%d (&x=%p)\n", x, static_cast<void*>(&x));
    return 0;
}
