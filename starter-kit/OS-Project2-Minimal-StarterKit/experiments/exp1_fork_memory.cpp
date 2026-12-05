// Experiment 1: after fork() parent and child have independent memory.
// The child changes a variable and a heap buffer; the parent must still see
// the values it had before fork(), and the child must start with a copy.
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>

int main() {
    int value = 42;
    double* heap = static_cast<double*>(std::malloc(4 * sizeof(double)));
    for (int i = 0; i < 4; ++i) heap[i] = 0.25 * i;

    pid_t pid = fork();
    if (pid < 0) {
        std::perror("fork");
        return 1;
    }
    if (pid == 0) {
        std::printf("child : inherited value=%d heap[3]=%.2f\n", value, heap[3]);
        value = 1000;
        heap[3] = -1.0;
        std::printf("child : after change value=%d heap[3]=%.2f\n", value, heap[3]);
        std::fflush(stdout);
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    std::printf("parent: after child exit value=%d heap[3]=%.2f\n", value, heap[3]);
    bool unchanged = value == 42 && heap[3] == 0.75;
    std::printf("prediction (parent unaffected): %s\n", unchanged ? "CONFIRMED" : "WRONG");
    std::free(heap);
    return unchanged ? 0 : 1;
}
