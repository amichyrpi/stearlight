#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

struct quest_open_how { uint64_t flags, mode, resolve; };
long quest_compat_openat2(long, int, const char *, const struct quest_open_how *, size_t);

int main(int argc, char **argv) {
    assert(argc == 2);
    int parent = open(argv[1], O_RDONLY | O_DIRECTORY);
    assert(parent >= 0);
    assert(mkdirat(parent, "root", 0700) == 0);
    int root = openat(parent, "root", O_PATH | O_DIRECTORY);
    assert(root >= 0 && mkdirat(root, "lib", 0700) == 0);
    int file = openat(root, "lib/value", O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(file >= 0 && write(file, "x", 1) == 1);
    close(file);
    file = openat(parent, "outside", O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(file >= 0);
    close(file);
    assert(symlinkat("/lib/value", root, "absolute") == 0);
    assert(symlinkat("../lib/value", root, "lib/relative") == 0);
    assert(symlinkat("../outside", root, "escape") == 0);
    assert(symlinkat("loop", root, "loop") == 0);

    struct quest_open_how how = { .flags = O_RDONLY, .resolve = 0x10 };
    const char *paths[] = {"/absolute", "lib/relative", "lib/../../lib/value"};
    for (unsigned i = 0; i < sizeof(paths) / sizeof(*paths); ++i) {
        int fd = quest_compat_openat2(0, root, paths[i], &how, sizeof(how));
        char value;
        assert(fd >= 0 && read(fd, &value, 1) == 1 && value == 'x');
        close(fd);
    }
    assert(quest_compat_openat2(0, root, "escape", &how, sizeof(how)) == -1 && errno == ENOENT);
    assert(quest_compat_openat2(0, root, "loop", &how, sizeof(how)) == -1 && errno == ELOOP);
    assert(quest_compat_openat2(0, root, "absolute/", &how, sizeof(how)) == -1 && errno == ENOTDIR);
    how.flags |= O_NOFOLLOW;
    assert(quest_compat_openat2(0, root, "absolute", &how, sizeof(how)) == -1 && errno == ELOOP);
    close(root);
    close(parent);
    puts("FEX openat2 fallback follows guest symlinks, preserves flags, and keeps paths within the guest root.");
}
