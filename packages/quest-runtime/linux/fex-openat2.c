#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

// FEX uses openat2(RESOLVE_IN_ROOT) to resolve x86 libraries. On Quest
// kernels that return ENOSYS, keep that lookup relative to its x86 root.
struct quest_open_how { uint64_t flags, mode, resolve; };
enum { in_root = 0x10, max_links = 40, max_directories = 128 };

static int close_directories(int *stack, int depth, int result) {
    int saved = errno;
    while (depth >= 0) close(stack[depth--]);
    errno = saved;
    return result;
}

static int open_in_root(int parent, const char *path, int flags, mode_t mode) {
    char pending[PATH_MAX];
    if (!path || !*path) { errno = path ? ENOENT : EFAULT; return -1; }
    if (strnlen(path, sizeof(pending)) == sizeof(pending)) { errno = ENAMETOOLONG; return -1; }
    strcpy(pending, path);
    int stack[max_directories], depth = 0, links = 0;
    stack[0] = openat(parent, ".", O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (stack[0] < 0) return -1;
    char *cursor = pending;
    for (;;) {
        while (*cursor == '/') ++cursor;
        if (!*cursor) {
            int fd = openat(stack[depth], ".", flags, mode);
            return close_directories(stack, depth, fd);
        }
        char *suffix = strchr(cursor, '/');
        if (suffix) *suffix++ = '\0';
        bool trailing = suffix != NULL;
        if (suffix) while (*suffix == '/') ++suffix;
        bool final = !suffix || !*suffix;
        if (!strcmp(cursor, ".") || !strcmp(cursor, "..")) {
            if (cursor[1] == '.' && depth) close(stack[depth--]);
            cursor = suffix ? suffix : cursor + strlen(cursor);
            continue;
        }
        if (final && ((flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL) ||
                      ((flags & O_NOFOLLOW) && !trailing))) {
            int fd = openat(stack[depth], cursor, flags | (trailing ? O_DIRECTORY : 0), mode);
            return close_directories(stack, depth, fd);
        }
        int node = openat(stack[depth], cursor, O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (node < 0) {
            int fd = -1;
            if (final && !trailing && errno == ENOENT && (flags & O_CREAT))
                fd = openat(stack[depth], cursor, flags | O_NOFOLLOW, mode);
            return close_directories(stack, depth, fd);
        }
        struct stat status;
        if (fstat(node, &status)) {
            close(node);
            return close_directories(stack, depth, -1);
        }
        if (S_ISLNK(status.st_mode)) {
            char link[PATH_MAX];
            ssize_t count = readlinkat(node, "", link, sizeof(link) - 1);
            close(node);
            if (count < 0) return close_directories(stack, depth, -1);
            if (++links > max_links) { errno = ELOOP; return close_directories(stack, depth, -1); }
            size_t left = suffix ? strlen(suffix) : 0;
            if (count + left + trailing >= sizeof(pending)) {
                errno = ENAMETOOLONG;
                return close_directories(stack, depth, -1);
            }
            if (link[0] == '/') while (depth) close(stack[depth--]);
            if (left) memmove(pending + count + 1, suffix, left);
            memcpy(pending, link, count);
            if (trailing) pending[count++] = '/';
            pending[count + left] = '\0';
            cursor = pending;
            continue;
        }
        if (final) {
            close(node);
            int fd = openat(stack[depth], cursor, flags | O_NOFOLLOW | (trailing ? O_DIRECTORY : 0), mode);
            return close_directories(stack, depth, fd);
        }
        if (!S_ISDIR(status.st_mode) || depth + 1 >= max_directories) {
            close(node);
            errno = S_ISDIR(status.st_mode) ? ENAMETOOLONG : ENOTDIR;
            return close_directories(stack, depth, -1);
        }
        stack[++depth] = node;
        cursor = suffix;
    }
}

#if defined(__aarch64__) && !defined(QUEST_OPENAT2_TEST)
// Preserve the variadic libc syscall ABI for all other numbers. No C vararg
// argument is read when it was omitted by the caller.
#define STRINGIFY_INNER(number) #number
#define STRINGIFY(number) STRINGIFY_INNER(number)
extern long quest_kernel_syscall(long number, ...);
__asm__(
    ".text\n"
    ".global syscall\n"
    ".type syscall, %function\n"
    "syscall:\n"
    "cmp x0, #" STRINGIFY(SYS_openat2) "\n"
    "b.eq quest_compat_openat2\n"
    ".hidden quest_kernel_syscall\n"
    ".type quest_kernel_syscall, %function\n"
    "quest_kernel_syscall:\n"
    "mov x8, x0\n"
    "mov x0, x1\n"
    "mov x1, x2\n"
    "mov x2, x3\n"
    "mov x3, x4\n"
    "mov x4, x5\n"
    "mov x5, x6\n"
    "svc #0\n"
    "cmn x0, #4095\n"
    "b.cs 1f\n"
    "ret\n"
    "1:\n"
    "stp x0, x30, [sp, #-16]!\n"
    "bl __errno_location\n"
    "ldp x1, x30, [sp], #16\n"
    "neg w1, w1\n"
    "str w1, [x0]\n"
    "mov x0, #-1\n"
    "ret\n"
    ".size syscall, .-syscall\n"
);
#endif

// Also callable by the host test, which deliberately exercises the fallback.
__attribute__((visibility("hidden"))) long
quest_compat_openat2(long number, int parent, const char *path,
                    const struct quest_open_how *how, size_t size) {
#if defined(__aarch64__) && !defined(QUEST_OPENAT2_TEST)
    long result = quest_kernel_syscall(number, parent, path, how, size);
    if (result >= 0 || errno != ENOSYS) return result;
#else
    (void)number;
#endif
    if (!how) { errno = EFAULT; return -1; }
    if (size != sizeof(*how) || how->flags > INT_MAX || how->mode > 07777) {
        errno = EINVAL;
        return -1;
    }
    if (!how->resolve) return openat(parent, path, (int)how->flags, (mode_t)how->mode);
    if (how->resolve != in_root) { errno = ENOSYS; return -1; }
    return open_in_root(parent, path, (int)how->flags, (mode_t)how->mode);
}
