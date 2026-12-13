#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/sem.h>
#include <sys/wait.h>
#include <unistd.h>

static int interrupt_at;

void semaphore_test_interrupt(int point) {
    if (point == interrupt_at) kill(getpid(), SIGKILL);
}

static pid_t fork_child(void) {
    pid_t parent = getpid();
    pid_t child = fork();
    assert(child >= 0);
    if (!child && (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent)) _exit(1);
    return child;
}

static void expect_killed(pid_t child) {
    int status;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

static void test_interrupted_commit(int sem) {
    struct sembuf lock = {0, -1, SEM_UNDO};
    pid_t interrupted = fork_child();
    if (!interrupted) {
        interrupt_at = 1;
        semop(sem, &lock, 1);
        _exit(1);
    }
    expect_killed(interrupted);
    assert(semctl(sem, 0, GETVAL) == 1);

    pid_t holder = fork_child();
    if (!holder) _exit(semop(sem, &lock, 1) != 0);
    int status;
    assert(waitpid(holder, &status, 0) == holder && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    interrupted = fork_child();
    if (!interrupted) {
        interrupt_at = 2;
        semctl(sem, 0, GETVAL);
        _exit(1);
    }
    expect_killed(interrupted);
    assert(semctl(sem, 0, GETVAL) == 1);
}

static void test_setval_reuses_slots(int sem) {
    int ready[2], release[2];
    assert(pipe(ready) == 0 && pipe(release) == 0);
    pid_t holders[32];
    for (size_t i = 0; i < sizeof(holders) / sizeof(*holders); ++i) {
        holders[i] = fork_child();
        if (!holders[i]) {
            close(release[1]);
            struct sembuf increase = {0, 1, SEM_UNDO};
            assert(semop(sem, &increase, 1) == 0);
            assert(write(ready[1], "1", 1) == 1);
            char byte;
            assert(read(release[0], &byte, 1) == 0);
            _exit(0);
        }
        char byte;
        assert(read(ready[0], &byte, 1) == 1);
    }
    assert(semctl(sem, 0, SETVAL, 1) == 0);
    struct sembuf lock = {0, -1, SEM_UNDO | IPC_NOWAIT};
    assert(semop(sem, &lock, 1) == 0);
    close(release[1]);
    for (size_t i = 0; i < sizeof(holders) / sizeof(*holders); ++i) {
        int status;
        assert(waitpid(holders[i], &status, 0) == holders[i] && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    close(release[0]);
    close(ready[0]);
    close(ready[1]);
    assert(semctl(sem, 0, GETVAL) == 0);
}

static void run_tests(void) {
    alarm(10);
    int sem = semget(0x7812, 2, IPC_CREAT | IPC_EXCL | 0600);
    assert(sem > 0);
    assert(semget(0x7812, 0, 0) == sem);
    assert(semget(0x7812, 2, IPC_CREAT | IPC_EXCL | 0600) == -1 && errno == EEXIST);
    assert(semctl(sem, 0, SETVAL, 1) == 0);
    struct sembuf blocked[] = {{0, -1, 0}, {1, -1, IPC_NOWAIT}};
    assert(semop(sem, blocked, 2) == -1 && errno == EAGAIN);
    assert(semctl(sem, 0, GETVAL) == 1);
    struct semid_ds status;
    assert(semctl(sem, 0, IPC_STAT, &status) == 0 && status.sem_nsems == 2);

    int ready[2];
    assert(pipe(ready) == 0);
    pid_t holder = fork_child();
    if (!holder) {
        struct sembuf lock = {0, -1, SEM_UNDO};
        assert(semop(sem, &lock, 1) == 0);
        assert(write(ready[1], "1", 1) == 1);
        pause();
        _exit(1);
    }
    char signal_byte;
    assert(read(ready[0], &signal_byte, 1) == 1);
    assert(semctl(sem, 0, GETVAL) == 0);
    pid_t waiter = fork_child();
    if (!waiter) {
        struct sembuf lock = {0, -1, SEM_UNDO};
        _exit(semop(sem, &lock, 1) != 0);
    }
    usleep(100000);
    assert(waitpid(waiter, NULL, WNOHANG) == 0);
    assert(kill(holder, SIGKILL) == 0);
    assert(waitpid(holder, NULL, 0) == holder);
    int result;
    assert(waitpid(waiter, &result, 0) == waiter && WIFEXITED(result) && WEXITSTATUS(result) == 0);
    assert(semctl(sem, 0, GETVAL) == 1);
    close(ready[0]);
    close(ready[1]);
    test_interrupted_commit(sem);
    test_setval_reuses_slots(sem);
    assert(semctl(sem, 0, IPC_RMID) == 0);
    assert(semget(0x7812, 0, 0) == -1 && errno == ENOENT);
    puts("Native SysV semaphore atomic operations, interrupted commits and SETVAL recovery passed.");
}

int main(void) {
    // Test children die if the worker aborts or times out. The supervisor
    // adopts and reaps any children that the worker could not collect.
    assert(prctl(PR_SET_CHILD_SUBREAPER, 1) == 0);
    pid_t worker = fork_child();
    if (!worker) {
        run_tests();
        return 0;
    }
    int status;
    assert(waitpid(worker, &status, 0) == worker);
    while (waitpid(-1, NULL, 0) > 0) {}
    return !(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
