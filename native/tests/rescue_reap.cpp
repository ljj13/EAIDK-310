// Exercise the private foreground waiter without executing e2fsck.
#include "../applets/rescue/volumes.cpp"

static pid_t child=-1;
extern "C" pid_t __real_fork();
extern "C" pid_t __wrap_fork() {
    child=__real_fork();
    if (!child) {
        alarm(10);
        for (;;) pause();
    }
    return child;
}
int main() {
    eaidk::handle_signals();
    if (signal(SIGINT,SIG_IGN)==SIG_ERR || raise(SIGTERM) || !eaidk::interrupted()) return 1;
    if (eaidk::recovery::interactive("/nonexistent")!=8 || child<=0) return 2;
    int status=0;
    return waitpid(child,&status,0)==-1 && errno==ECHILD ? 0 : 3;
}
