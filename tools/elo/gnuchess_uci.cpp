// Host tournament entry point for the unmodified GNU Chess 6.2.5 UCI engine.
// Its two stream descriptors normally connect to the interactive GNU front end.
#include <unistd.h>

int pipefd_a2e[2] = {STDIN_FILENO, -1};
int pipefd_e2a[2] = {-1, STDOUT_FILENO};

namespace engine {
int main_engine(int argc, char** argv);
}

int main(int argc, char** argv) {
    return engine::main_engine(argc, argv);
}
