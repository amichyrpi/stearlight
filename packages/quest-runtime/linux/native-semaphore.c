#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/sem.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

// SteamVR uses System V semaphores for named interprocess locks. Quest
// kernels without CONFIG_SYSVIPC can share this table within one session.
#ifndef QUEST_SEMAPHORE_PATH
#define QUEST_SEMAPHORE_PATH "/dev/shm/stearlight-sysv-sem"
#endif
enum { sets = 64, values = 16, owners = 32, maximum = 32767 };

// The same session starts both glibc and musl programs.
extern int format_path(char *, size_t, const char *, ...)
    __asm__("snprintf") __attribute__((format(printf, 3, 4)));
extern int scan_stat(const char *, const char *, ...)
    __asm__("sscanf") __attribute__((format(scanf, 2, 3)));

struct owner {
    pid_t pid;
    unsigned long long birth;
    int adjustment[values];
};

struct semaphore {
    int id, count;
    key_t key;
    unsigned short mode, value[values];
    pid_t pid[values];
    time_t created, operated;
    struct owner undo[owners];
};

struct table {
    unsigned sequence;
    int next_id;
    struct semaphore slots[sets];
    int pending_slot;
    struct semaphore before;
};

// Every writer holds the flock. A process killed mid-write leaves the
// snapshot published for the next lock holder to restore, even if recovery
// itself was interrupted. The futex timeout covers a missed wake on death.
static void recover(struct table *state) {
    int slot = __atomic_load_n(&state->pending_slot, __ATOMIC_ACQUIRE);
    if (!slot) return;
    if (slot > 0 && slot <= sets) state->slots[slot - 1] = state->before;
    __atomic_store_n(&state->pending_slot, 0, __ATOMIC_RELEASE);
}

static void begin_update(struct table *state, const struct semaphore *sem) {
    state->before = *sem;
    __atomic_store_n(&state->pending_slot, (int)(sem - state->slots) + 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

#ifdef QUEST_SEMAPHORE_TEST
void semaphore_test_interrupt(int point);
#endif

static struct table *acquire(int *fd) {
    *fd = open(QUEST_SEMAPHORE_PATH, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (*fd < 0) return NULL;
    struct stat status;
    if (!flock(*fd, LOCK_EX) && !fstat(*fd, &status) &&
        (status.st_size == sizeof(struct table) || !ftruncate(*fd, sizeof(struct table)))) {
        struct table *state = mmap(NULL, sizeof(*state), PROT_READ | PROT_WRITE, MAP_SHARED, *fd, 0);
        if (state != MAP_FAILED) {
            recover(state);
            return state;
        }
    }
    int error = errno;
    close(*fd);
    errno = error;
    return NULL;
}

static int finish(struct table *state, int fd, int result, int error) {
    munmap(state, sizeof(*state));
    close(fd);
    if (result < 0) errno = error;
    return result;
}

static void changed(struct table *state) {
    __atomic_store_n(&state->pending_slot, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&state->sequence, 1, __ATOMIC_RELEASE);
    syscall(SYS_futex, &state->sequence, FUTEX_WAKE, INT32_MAX, NULL, NULL, 0);
}

static struct semaphore *lookup(struct table *state, int id) {
    for (int i = 0; id > 0 && i < sets; ++i)
        if (state->slots[i].id == id) return &state->slots[i];
    return NULL;
}

// Start time distinguishes a reused PID from a live SEM_UNDO holder.
static unsigned long long birth(pid_t pid) {
    char path[64], line[4096];
    format_path(path, sizeof(path), "/proc/%d/stat", pid);
    FILE *stream = fopen(path, "re");
    if (!stream) return 0;
    char *result = fgets(line, sizeof(line), stream);
    fclose(stream);
    if (!result) return 0;
    char *tail = strrchr(line, ')');
    char state;
    unsigned long long start;
    if (!tail || scan_stat(tail + 1,
        " %c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu",
        &state, &start) != 2 || state == 'Z' || state == 'X') return 0;
    return start;
}

static void reap_owners(struct table *state, struct semaphore *sem) {
    for (int i = 0; i < owners; ++i) {
        struct owner *owner = &sem->undo[i];
        if (!owner->pid || birth(owner->pid) == owner->birth) continue;
        begin_update(state, sem);
        for (int j = 0; j < sem->count; ++j) {
            int next = sem->value[j] + owner->adjustment[j];
            sem->value[j] = next < 0 ? 0 : next > maximum ? maximum : next;
        }
#ifdef QUEST_SEMAPHORE_TEST
        semaphore_test_interrupt(2);
#endif
        memset(owner, 0, sizeof(*owner));
        changed(state);
    }
}

int semget(key_t key, int count, int flags) {
    if (count < 0 || count > values) { errno = EINVAL; return -1; }
    int fd;
    struct table *state = acquire(&fd);
    if (!state) return -1;
    struct semaphore *free_slot = NULL;
    for (int i = 0; i < sets; ++i) {
        struct semaphore *sem = &state->slots[i];
        if (!sem->id) {
            if (!free_slot) free_slot = sem;
        } else if (key != IPC_PRIVATE && sem->key == key) {
            if ((flags & (IPC_CREAT | IPC_EXCL)) == (IPC_CREAT | IPC_EXCL))
                return finish(state, fd, -1, EEXIST);
            return count > sem->count ? finish(state, fd, -1, EINVAL) : finish(state, fd, sem->id, 0);
        }
    }
    if (key != IPC_PRIVATE && !(flags & IPC_CREAT)) return finish(state, fd, -1, ENOENT);
    if (!count) return finish(state, fd, -1, EINVAL);
    if (!free_slot || state->next_id == INT32_MAX) return finish(state, fd, -1, ENOSPC);
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->key = key;
    free_slot->count = count;
    free_slot->mode = flags & 0777;
    free_slot->created = time(NULL);
    free_slot->id = ++state->next_id;
    return finish(state, fd, free_slot->id, 0);
}

int semctl(int id, int number, int command, ...) {
    int fd;
    struct table *state = acquire(&fd);
    if (!state) return -1;
    struct semaphore *sem = lookup(state, id);
    if (!sem) return finish(state, fd, -1, EINVAL);
    reap_owners(state, sem);
    if (command == IPC_RMID) {
        begin_update(state, sem);
        memset(sem, 0, sizeof(*sem));
        changed(state);
        return finish(state, fd, 0, 0);
    }
    if (number < 0 || number >= sem->count) return finish(state, fd, -1, EINVAL);
    if (command == GETVAL) return finish(state, fd, sem->value[number], 0);
    if (command == GETPID) return finish(state, fd, sem->pid[number], 0);
    va_list args;
    va_start(args, command);
    int result = 0, error = 0;
    if (command == SETVAL) {
        int value = va_arg(args, int);
        if (value < 0 || value > maximum) { result = -1; error = ERANGE; }
        else {
            begin_update(state, sem);
            sem->value[number] = value;
            sem->pid[number] = getpid();
            sem->created = time(NULL);
            for (int i = 0; i < owners; ++i) {
                struct owner *owner = &sem->undo[i];
                if (!owner->pid) continue;
                owner->adjustment[number] = 0;
                int remaining = 0;
                for (int j = 0; j < sem->count; ++j) remaining |= owner->adjustment[j];
                if (!remaining) owner->pid = 0;
            }
            changed(state);
        }
    } else if (command == IPC_STAT) {
        struct semid_ds *status = va_arg(args, struct semid_ds *);
        memset(status, 0, sizeof(*status));
        status->sem_perm.uid = status->sem_perm.cuid = getuid();
        status->sem_perm.gid = status->sem_perm.cgid = getgid();
        status->sem_perm.mode = sem->mode;
        status->sem_nsems = sem->count;
        status->sem_ctime = sem->created;
        status->sem_otime = sem->operated;
    } else { result = -1; error = EINVAL; }
    va_end(args);
    return finish(state, fd, result, error);
}

int semop(int id, struct sembuf *operations, size_t count) {
    if (!count || count > 128) { errno = count ? E2BIG : EINVAL; return -1; }
    int fd;
    struct table *state = acquire(&fd);
    if (!state) return -1;
    int waited = 0;
    for (;;) {
        struct semaphore *sem = lookup(state, id);
        if (!sem) return finish(state, fd, -1, waited ? EIDRM : EINVAL);
        reap_owners(state, sem);
        unsigned short next[values];
        int adjustment[values] = {0};
        memcpy(next, sem->value, sizeof(next));
        int blocked = 0, needs_undo = 0;
        for (size_t i = 0; i < count; ++i) {
            struct sembuf op = operations[i];
            if (op.sem_num >= sem->count) return finish(state, fd, -1, EFBIG);
            int value = next[op.sem_num] + op.sem_op;
            if (value < 0 || (!op.sem_op && value)) {
                if (op.sem_flg & IPC_NOWAIT) return finish(state, fd, -1, EAGAIN);
                blocked = 1;
                break;
            }
            if (value > maximum) return finish(state, fd, -1, ERANGE);
            next[op.sem_num] = value;
            if (op.sem_op && (op.sem_flg & SEM_UNDO)) {
                adjustment[op.sem_num] -= op.sem_op;
                needs_undo = 1;
            }
        }
        if (!blocked) {
            pid_t pid = getpid();
            struct owner *owner = NULL;
            unsigned long long start = 0;
            int remaining = 0;
            if (needs_undo) {
                start = birth(pid);
                for (int i = 0; i < owners; ++i) {
                    if (sem->undo[i].pid == pid) { owner = &sem->undo[i]; break; }
                    if (!sem->undo[i].pid && !owner) owner = &sem->undo[i];
                }
                if (!owner || !start) return finish(state, fd, -1, ENOSPC);
                for (int i = 0; i < sem->count; ++i) {
                    adjustment[i] += owner->adjustment[i];
                    if (adjustment[i] < -maximum || adjustment[i] > maximum)
                        return finish(state, fd, -1, ERANGE);
                    remaining |= adjustment[i];
                }
            }
            begin_update(state, sem);
            if (owner) {
                memcpy(owner->adjustment, adjustment, sizeof(adjustment));
                owner->birth = start;
                owner->pid = remaining ? pid : 0;
            }
#ifdef QUEST_SEMAPHORE_TEST
            semaphore_test_interrupt(1);
#endif
            memcpy(sem->value, next, sizeof(next));
            for (size_t i = 0; i < count; ++i) sem->pid[operations[i].sem_num] = pid;
            sem->operated = time(NULL);
            changed(state);
            return finish(state, fd, 0, 0);
        }
        unsigned sequence = __atomic_load_n(&state->sequence, __ATOMIC_ACQUIRE);
        if (flock(fd, LOCK_UN)) return finish(state, fd, -1, errno);
        // A killed SEM_UNDO owner cannot notify waiters itself.
        const struct timespec retry = { .tv_nsec = 50000000 };
        if (syscall(SYS_futex, &state->sequence, FUTEX_WAIT, sequence, &retry, NULL, 0) < 0 &&
            errno == EINTR) return finish(state, fd, -1, EINTR);
        if (flock(fd, LOCK_EX)) return finish(state, fd, -1, errno);
        recover(state);
        waited = 1;
    }
}
