#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <linux/capability.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "power_actions.h"

#define PACKAGE "net.stearlight.quest"
#define SETUP_FAILURE 125
#define REPO "home/stearlight/.local/share/flatpak"
#define DIRECTORY (O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
#define PHANTOM_SETTING " settings_enable_monitor_phantom_procs"
#define SETTINGS "/system/bin/timeout -k 1 4 /system/bin/settings "

static volatile sig_atomic_t stopping;

struct identity {
    uid_t uid;
    gid_t gid;
    gid_t groups[64];
    size_t count;
    char context[256];
};

static int failed(const char *operation) {
    fprintf(stderr, "Stearlight chroot: %s: %s\n", operation, strerror(errno));
    return SETUP_FAILURE;
}

static void stop(int unused) {
    (void)unused;
    stopping = 1;
}

static int read_text(int directory, const char *path, char *buffer, size_t capacity) {
    int fd = openat(directory, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t length = read(fd, buffer, capacity - 1);
    close(fd);
    if (length <= 0) return -1;
    buffer[length] = '\0';
    return 0;
}

static int app_identity(int process, struct identity *app) {
    char name[256], status[4096];
    if (read_text(process, "cmdline", name, sizeof(name)) || strcmp(name, PACKAGE) ||
        read_text(process, "status", status, sizeof(status)) ||
        read_text(process, "attr/current", app->context, sizeof(app->context))) return -1;
    app->context[strcspn(app->context, "\n")] = '\0';
    const char *uid = strstr(status, "\nUid:");
    const char *gid = strstr(status, "\nGid:");
    const char *groups = strstr(status, "\nGroups:");
    uid_t effective;
    gid_t effective_group;
    if (!uid || !gid || !groups || sscanf(uid + 5, "%u %u", &app->uid, &effective) != 2 ||
        sscanf(gid + 5, "%u %u", &app->gid, &effective_group) != 2 ||
        app->uid % 100000 < 10000 || app->uid % 100000 >= 20000 ||
        app->uid != effective || app->gid != effective_group || app->gid != app->uid ||
        strncmp(app->context, "u:r:untrusted_app", 17)) return -1;
    groups += 8;
    while (*groups == ' ' || *groups == '\t') {
        while (*groups == ' ' || *groups == '\t') ++groups;
        if (*groups == '\n') break;
        char *end;
        unsigned long group = strtoul(groups, &end, 10);
        if (end == groups || group < 1000 || group > UINT_MAX ||
            app->count == sizeof(app->groups) / sizeof(*app->groups)) return -1;
        app->groups[app->count++] = (gid_t)group;
        groups = end;
    }
    return 0;
}

static int write_at(int directory, const char *path, const char *text) {
    int fd = openat(directory, path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    size_t bytes = strlen(text);
    ssize_t count = write(fd, text, bytes);
    close(fd);
    return count == (ssize_t)bytes ? 0 : -1;
}

static bool read_phantom_setting(char value[16]) {
    FILE *query = popen(SETTINGS "get global" PHANTOM_SETTING " </dev/null", "r");
    if (!query) return false;
    bool read = fgets(value, 16, query) != NULL;
    if (pclose(query) != 0 || !read) return false;
    value[strcspn(value, "\r\n")] = '\0';
    return true;
}

static bool disable_phantom_monitor(char previous[16]) {
    if (!read_phantom_setting(previous)) {
        fprintf(stderr, "Stearlight chroot: cannot read Android phantom monitor setting\n");
        return false;
    }
    if (strcmp(previous, "null") && strcmp(previous, "true")) return false;
    if (system(SETTINGS "put global" PHANTOM_SETTING " false </dev/null") != 0)
        fprintf(stderr, "Stearlight chroot: cannot disable Android phantom monitor\n");
    return true;
}

static void restore_phantom_monitor(const char *previous) {
    char current[16];
    if (!read_phantom_setting(current) || strcmp(current, "false")) return;
    const char *restore = !strcmp(previous, "null")
        ? SETTINGS "delete global" PHANTOM_SETTING " >/dev/null </dev/null"
        : SETTINGS "put global" PHANTOM_SETTING " true </dev/null";
    if (system(restore) != 0)
        fprintf(stderr, "Stearlight chroot: cannot restore Android phantom monitor\n");
}

static void protect_services(int group, int owner) {
    int fd = openat(group, "cgroup.procs", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    FILE *list = fdopen(fd, "r");
    if (!list) { close(fd); return; }
    int pid;
    while (fscanf(list, "%d", &pid) == 1) {
        if (pid <= 1) continue;
        char path[64], name[64], score[16];
        snprintf(path, sizeof(path), "/proc/%d", pid);
        int process = open(path, DIRECTORY);
        if (process < 0) continue;
        if (!read_text(process, "comm", name, sizeof(name))) {
            bool core = !strcmp(name, "vrserver\n") || !strcmp(name, "vrcompositor\n");
            if (owner) {
                char status[4096];
                int parent;
                core = !strncmp(name, "libquest_audio_", 15) &&
                    !read_text(process, "status", status, sizeof(status));
                const char *line = core ? strstr(status, "\nPPid:") : NULL;
                core = line && sscanf(line + 6, "%d", &parent) == 1 && parent == owner;
            }
            if (core && !read_text(process, "oom_score_adj", score, sizeof(score)) && atoi(score) > -300)
                write_at(process, "oom_score_adj", "-300");
        }
        close(process);
    }
    fclose(list);
}

static int directory_at(int root, const char *path) {
    char buffer[PATH_MAX];
    if (strlen(path) >= sizeof(buffer)) { errno = ENAMETOOLONG; return -1; }
    strcpy(buffer, path);
    int current = fcntl(root, F_DUPFD_CLOEXEC, 3);
    char *next;
    for (char *part = strtok_r(buffer, "/", &next); part && current >= 0;
         part = strtok_r(NULL, "/", &next)) {
        int child = openat(current, part, DIRECTORY);
        close(current);
        current = child;
    }
    return current;
}

static void fd_path(int fd, char path[64]) {
    snprintf(path, 64, "/proc/self/fd/%d", fd);
}

static int open_power_channel(int state, const struct identity *app) {
    if (state < 0 || mkfifoat(state, QUEST_POWER_FIFO, 0600)) return -1;
    int fd = openat(state, QUEST_POWER_FIFO, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    struct stat status;
    if (fd >= 0 && !fstat(fd, &status) && S_ISFIFO(status.st_mode) && status.st_uid == 0 &&
        !fchown(fd, 0, app->gid) && !fchmod(fd, 0660)) return fd;
    if (fd >= 0) close(fd);
    unlinkat(state, QUEST_POWER_FIFO, 0);
    return -1;
}

static void handle_power_request(int fd) {
    if (fd < 0) return;
    char requests[16];
    ssize_t count = read(fd, requests, sizeof(requests));
    for (ssize_t i = 0; i < count; ++i) {
        const char *command;
        switch (requests[i]) {
            case QUEST_POWER_SLEEP:
                command = "/system/bin/timeout -k 1 4 /system/bin/input keyevent KEYCODE_SLEEP </dev/null";
                break;
            case QUEST_POWER_OFF:
                command = "/system/bin/timeout -k 1 4 /system/bin/am start --user current "
                    "-n android/com.android.internal.app.ShutdownActivity "
                    "-a com.android.internal.intent.action.REQUEST_SHUTDOWN "
                    "--ez android.intent.extra.KEY_CONFIRM false </dev/null";
                break;
            case QUEST_POWER_REBOOT:
                command = "/system/bin/timeout -k 1 4 /system/bin/am start --user current "
                    "-n android/com.android.internal.app.ShutdownActivity -a android.intent.action.REBOOT "
                    "--ez android.intent.extra.KEY_CONFIRM false </dev/null";
                break;
            default:
                continue;
        }
        fprintf(stderr, "Stearlight chroot: dispatching headset power action %c\n", requests[i]);
        if (system(command) != 0) fprintf(stderr, "Stearlight chroot: Android power action failed\n");
        return;
    }
}

static int bind_fd(const char *source, int target) {
    char dest[64];
    fd_path(target, dest);
    return mount(source, dest, NULL, MS_BIND, NULL);
}

static int bind_directory(const char *source, int root, const char *path, unsigned long attributes) {
    int dest = directory_at(root, path);
    if (dest < 0) return -1;
    int result = bind_fd(source, dest);
    close(dest);
    if (result || !attributes) return result;
    // The pre-bind fd still pins the covered directory. Open the mounted
    // directory before changing its per-mount flags.
    dest = directory_at(root, path);
    if (dest < 0) return -1;
    char mounted[64];
    fd_path(dest, mounted);
    result = mount(NULL, mounted, NULL, MS_BIND | MS_REMOUNT | attributes, NULL);
    close(dest);
    return result;
}

static int bind_app_directory(int files, const char *directory, int root, const char *path) {
    int source = directory_at(files, directory);
    if (source < 0) return -1;
    char source_path[64];
    fd_path(source, source_path);
    int result = bind_directory(source_path, root, path, 0);
    close(source);
    return result;
}

static int private_devices(int files, int root, gid_t gid) {
    int point = directory_at(root, "dev");
    if (point < 0) return -1;
    char path[64];
    fd_path(point, path);
    int result = mount("tmpfs", path, "tmpfs", MS_NOSUID | MS_NOEXEC, "mode=0755,size=64k");
    close(point);
    if (result) return -1;
    int dev = directory_at(root, "dev");
    if (dev < 0) return -1;
    static const char *nodes[] = {"/dev/null", "/dev/zero", "/dev/full", "/dev/random",
                                  "/dev/urandom", "/dev/kgsl-3d0", "/dev/ashmem", "/dev/ion"};
    for (size_t i = 0; i < sizeof(nodes) / sizeof(*nodes); ++i) {
        struct stat st;
        if (stat(nodes[i], &st)) {
            if (i < 5) { result = -1; break; }
            continue;
        }
        int node = openat(dev, nodes[i] + 5, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (node < 0) { result = -1; break; }
        result = bind_fd(nodes[i], node);
        close(node);
        if (result) break;
    }
    if (!result && !access("/dev/dri", F_OK))
        result = mkdirat(dev, "dri", 0755) ||
            bind_directory("/dev/dri", dev, "dri", MS_RDONLY | MS_NOSUID | MS_NOEXEC);
    if (!result && !access("/dev/dma_heap", F_OK))
        result = mkdirat(dev, "dma_heap", 0755) ||
            bind_directory("/dev/dma_heap", dev, "dma_heap", MS_RDONLY | MS_NOSUID | MS_NOEXEC);
    if (!result)
        result = mkdirat(dev, "shm", 0755) || bind_app_directory(files, "shm", dev, "shm") ||
            mkdirat(dev, "pts", 0755) || symlinkat("pts/ptmx", dev, "ptmx") ||
            symlinkat("/proc/self/fd", dev, "fd") ||
            symlinkat("fd/0", dev, "stdin") || symlinkat("fd/1", dev, "stdout") ||
            symlinkat("fd/2", dev, "stderr");
    if (!result) {
        int pts = directory_at(dev, "pts");
        if (pts < 0) result = -1;
        else {
            char options[96];
            snprintf(options, sizeof(options), "newinstance,ptmxmode=0666,mode=0620,gid=%u", gid);
            fd_path(pts, path);
            result = mount("devpts", path, "devpts", MS_NOSUID | MS_NOEXEC, options);
            close(pts);
        }
    }
    close(dev);
    return result ? -1 : 0;
}

static int session_mounts(int files, int root, const char *alias, const char *legacy, gid_t gid) {
    const unsigned long attributes = MS_NOSUID | MS_NODEV | MS_NOEXEC;
    if (bind_directory("/proc", root, "proc", attributes) ||
        bind_directory("/sys", root, "sys", attributes | MS_RDONLY) || private_devices(files, root, gid) ||
        bind_app_directory(files, "tmp", root, "tmp") ||
        bind_app_directory(files, "state", root, "run/stearlight/quest") ||
        bind_app_directory(root, REPO, root, alias) ||
        (legacy && bind_app_directory(root, REPO, root, legacy))) return -1;
    return 0;
}

static int lease(int app, int timeout) {
    struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };
    int result = poll(&input, 1, timeout);
    if (stopping || result > 0) return 0;
    struct stat status;
    return (result == 0 || errno == EINTR) && !fstatat(app, "stat", &status, 0);
}

static void cleanup(int group, const char *membership) {
    for (;;) {
        // Freeze before enumerating the group so services cannot fork their
        // way out of the shutdown while the app switches back to PRoot.
        write_at(group, "cgroup.freeze", "1");
        int fd = openat(group, "cgroup.procs", O_RDONLY | O_CLOEXEC);
        FILE *list = fd < 0 ? NULL : fdopen(fd, "r");
        bool found = false;
        if (list) {
            int pid;
            while (fscanf(list, "%d", &pid) == 1) {
                if (pid <= 1) continue;
                char path[64], actual[512];
                snprintf(path, sizeof(path), "/proc/%d/cgroup", pid);
                if (!read_text(AT_FDCWD, path, actual, sizeof(actual)) && strstr(actual, membership)) {
                    kill(pid, SIGKILL);
                    found = true;
                }
            }
            fclose(list);
        } else if (fd >= 0) close(fd);
        write_at(group, "cgroup.freeze", "0");
        while (waitpid(-1, NULL, WNOHANG) > 0) {}
        if (!found) return;
        usleep(20000);
    }
}

static void guest(int root, const struct identity *app, int gate, bool no_sysv) {
    char start;
    if (read(gate, &start, 1) != 1) _exit(SETUP_FAILURE);
    close(gate);
    // Some root managers give their command tree full OOM immunity. Start
    // the guest at normal priority and protect a few services by name.
    if (write_at(AT_FDCWD, "/proc/self/oom_score_adj", "0"))
        _exit(failed("resetting the Linux guest OOM priority"));
    int context = open("/proc/self/attr/current", O_WRONLY | O_CLOEXEC);
    if (context < 0 || fchdir(root) || chroot(".") || chdir("/home/stearlight"))
        _exit(failed("entering the Linux filesystem"));
    close(root);
    int input = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (input < 0 || dup2(input, STDIN_FILENO) < 0) _exit(failed("opening guest stdin"));
    close(input);
    struct __user_cap_header_struct caps = { .version = _LINUX_CAPABILITY_VERSION_3 };
    struct __user_cap_data_struct empty[2] = {{0}, {0}};
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || setgroups(app->count, app->groups) ||
        setresgid(app->gid, app->gid, app->gid) || setresuid(app->uid, app->uid, app->uid) ||
        syscall(SYS_capset, &caps, empty)) _exit(failed("dropping Android root privileges"));
    size_t length = strlen(app->context);
    if (write(context, app->context, length + 1) != (ssize_t)(length + 1))
        _exit(failed("restoring the app SELinux context"));
    close(context);
    if (clearenv() || setenv("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin", 1) ||
        setenv("QUEST_NATIVE_PULSE", "1", 1) ||
        setenv("STEARLIGHT_LINUX_BACKEND", "chroot", 1) ||
        (no_sysv && setenv("STEARLIGHT_CHROOT_NO_SYSV_SHM", "1", 1)))
        _exit(failed("preparing the guest environment"));
    int ready = open("/run/stearlight/quest/chroot.started",
                     O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (ready < 0) _exit(failed("publishing the chroot startup"));
    close(ready);
    signal(SIGPIPE, SIG_DFL);
    execl("/bin/bash", "bash", "/opt/quest/start-session.sh", (char *)NULL);
    _exit(failed("executing the Linux session"));
}

int main(int argc, char **argv) {
    if (argc != 3 || geteuid() != 0) return SETUP_FAILURE;
    char *end;
    long owner = strtol(argv[1], &end, 10);
    if (*end || owner <= 1 || owner > INT_MAX) return SETUP_FAILURE;
    char path[256];
    snprintf(path, sizeof(path), "/proc/%ld", owner);
    int process = open(path, DIRECTORY);
    struct identity app = {0};
    if (process < 0 || app_identity(process, &app)) {
        errno = EPERM;
        return failed("verifying the Android app identity");
    }
    char canonical[256], alias[PATH_MAX];
    snprintf(canonical, sizeof(canonical), "/data/user/%u/" PACKAGE "/files", app.uid / 100000);
    const char *legacy = app.uid / 100000 == 0 ? "data/data/" PACKAGE "/files/rootfs/" REPO : NULL;
    if (strcmp(argv[2], canonical) && !(legacy && !strcmp(argv[2], "/data/data/" PACKAGE "/files")))
        return SETUP_FAILURE;
    snprintf(alias, sizeof(alias), "%s/rootfs/" REPO, canonical + 1);
    int files = open(canonical, DIRECTORY);
    struct stat status;
    if (files < 0 || fstat(files, &status) || status.st_uid != app.uid) return SETUP_FAILURE;
    int root = directory_at(files, "rootfs");
    if (root < 0 || fstat(root, &status) || status.st_uid != app.uid || !lease(process, 0))
        return failed("verifying the Linux filesystem");
    if (unshare(CLONE_NEWNS | CLONE_NEWUTS) ||
        mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) || sethostname("frame", 5))
        return failed("creating private Linux namespaces");
    // The preflight descriptors pin mount objects in the parent namespace.
    close(root);
    close(files);
    files = open(canonical, DIRECTORY);
    root = files < 0 ? -1 : directory_at(files, "rootfs");
    if (root < 0 || fstat(root, &status) || status.st_uid != app.uid)
        return failed("reopening the Linux filesystem in its namespace");
    char source[64];
    fd_path(root, source);
    if (bind_fd(source, root)) return failed("mounting the Linux filesystem");
    close(root);
    root = directory_at(files, "rootfs");
    if (root < 0 || session_mounts(files, root, alias, legacy, app.gid))
        return failed("preparing private mounts");

    snprintf(path, sizeof(path), "/sys/fs/cgroup/uid_%u/pid_%ld", app.uid, owner);
    int parent = open(path, DIRECTORY);
    char name[64], membership[256];
    snprintf(name, sizeof(name), "stearlight-%d", getpid());
    snprintf(membership, sizeof(membership), "0::/uid_%u/pid_%ld/%s\n", app.uid, owner, name);
    if (parent < 0 || mkdirat(parent, name, 0700)) return failed("creating the app process group");
    int group = directory_at(parent, name);
    int result = SETUP_FAILURE, gate[2], phantom_lock = -1, power = -1;
    int power_dir = directory_at(files, "tmp");
    char previous_phantom[16];
    bool phantom_changed = false;
    if (group < 0 || write_at(group, "cgroup.freeze", "0") ||
        prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) || pipe2(gate, O_CLOEXEC)) {
        failed("preparing session cleanup");
        goto done;
    }
    struct sigaction action = { .sa_handler = stop };
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    signal(SIGPIPE, SIG_IGN);
    long segment = syscall(SYS_shmget, 0, 1, 01000 | 0600);
    bool no_sysv = segment < 0 && errno == ENOSYS;
    if (segment >= 0) syscall(SYS_shmctl, segment, 0, NULL);
    pid_t child = fork();
    if (child == 0) {
        close(gate[1]);
        guest(root, &app, gate[0], no_sysv);
    }
    close(gate[0]);
    if (child > 0) {
        power = open_power_channel(power_dir, &app);
        // Settings.Global is shared across Android users. The lease owns
        // its original value until the rooted session has fully exited.
        phantom_lock = open("/data/system/stearlight-phantom.lock",
                            O_CREAT | O_RDONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (phantom_lock >= 0) {
            for (int attempt = 0; attempt < 30 && lease(process, 0); ++attempt) {
                if (!flock(phantom_lock, LOCK_EX | LOCK_NB)) {
                    phantom_changed = disable_phantom_monitor(previous_phantom);
                    break;
                }
                if (errno != EWOULDBLOCK) break;
                usleep(100000);
            }
        }
        snprintf(path, sizeof(path), "%d", child);
        if (lease(process, 0) && !write_at(group, "cgroup.procs", path) &&
            write(gate[1], "1", 1) == 1) {
            int exit_status;
            unsigned ticks = 0;
            while (lease(process, 250)) {
                pid_t exited = waitpid(child, &exit_status, WNOHANG);
                if (exited == child) {
                    result = WIFEXITED(exit_status) ? WEXITSTATUS(exit_status) : 1;
                    break;
                }
                if (exited < 0 && errno != EINTR) break;
                handle_power_request(power);
                if (ticks++ % 20 == 0) {
                    protect_services(group, 0);
                    protect_services(parent, (int)owner);
                }
                // Reap adopted service processes without consuming the leader's exit.
                siginfo_t orphan = {0};
                while (!waitid(P_ALL, 0, &orphan, WEXITED | WNOHANG | WNOWAIT) &&
                       orphan.si_pid > 0 && orphan.si_pid != child) {
                    waitpid(orphan.si_pid, NULL, WNOHANG);
                    orphan.si_pid = 0;
                }
            }
        } else {
            failed("starting the supervised guest");
            kill(child, SIGKILL);
        }
    } else failed("forking the supervised guest");
    close(gate[1]);
    cleanup(group, membership);
done:
    if (power >= 0) {
        unlinkat(power_dir, QUEST_POWER_FIFO, 0);
        close(power);
    }
    if (power_dir >= 0) close(power_dir);
    if (phantom_changed) restore_phantom_monitor(previous_phantom);
    if (phantom_lock >= 0) close(phantom_lock);
    if (group >= 0) close(group);
    if (unlinkat(parent, name, AT_REMOVEDIR)) failed("removing the app process group");
    return result;
}
