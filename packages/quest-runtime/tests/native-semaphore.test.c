#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/sem.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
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
    pid_t holder = fork();
    assert(holder >= 0);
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
    pid_t waiter = fork();
    assert(waiter >= 0);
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
    assert(semctl(sem, 0, IPC_RMID) == 0);
    assert(semget(0x7812, 0, 0) == -1 && errno == ENOENT);
    puts("Native SysV semaphores preserve keyed locks, atomic operations, and SEM_UNDO after owner death.");
}
