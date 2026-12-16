#pragma once

#include "../app/src/main/cpp/power_actions.h"
#include <dbus/dbus.h>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace questLoginPower {

constexpr auto service = "org.freedesktop.login1";
constexpr auto path = "/org/freedesktop/login1";
constexpr auto manager = "org.freedesktop.login1.Manager";
constexpr auto channel = "/tmp/" QUEST_POWER_FIFO;

inline bool rooted() {
    const char* backend = std::getenv("STEARLIGHT_LINUX_BACKEND");
    return backend && !std::strcmp(backend, "chroot");
}

inline bool available() {
    struct stat status{};
    return rooted() && !lstat(channel, &status) && S_ISFIFO(status.st_mode) &&
        status.st_uid == 0 && !access(channel, W_OK);
}

inline bool owns(DBusMessage* request) {
    return dbus_message_has_path(request, path);
}

inline DBusMessage* handle(DBusMessage* request) {
    struct Method { const char* name; const char* capability; char action; };
    constexpr Method methods[] = {
        {"Suspend", "CanSuspend", QUEST_POWER_SLEEP},
        {"PowerOff", "CanPowerOff", QUEST_POWER_OFF},
        {"Reboot", "CanReboot", QUEST_POWER_REBOOT},
    };
    for (const auto& method : methods) {
        if (dbus_message_is_method_call(request, manager, method.capability)) {
            if (!dbus_message_has_signature(request, ""))
                return dbus_message_new_error(request, DBUS_ERROR_INVALID_ARGS, "Expected no arguments");
            auto* reply = dbus_message_new_method_return(request);
            const char* capability = available() ? "yes" : "na";
            if (reply) dbus_message_append_args(reply, DBUS_TYPE_STRING, &capability, DBUS_TYPE_INVALID);
            return reply;
        }
        if (!dbus_message_is_method_call(request, manager, method.name)) continue;
        if (!dbus_message_has_signature(request, "b"))
            return dbus_message_new_error(request, DBUS_ERROR_INVALID_ARGS, "Expected a boolean");
        // Opening both ends keeps a concurrent supervisor exit from delivering SIGPIPE.
        int fd = available() ? open(channel, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW) : -1;
        struct stat status{};
        bool queued = fd >= 0 && !fstat(fd, &status) && S_ISFIFO(status.st_mode) && status.st_uid == 0 &&
            write(fd, &method.action, sizeof(method.action)) == sizeof(method.action);
        if (fd >= 0) close(fd);
        if (queued) return dbus_message_new_method_return(request);
        return dbus_message_new_error(request, DBUS_ERROR_NOT_SUPPORTED,
                                      "Headset power requires an active rooted session");
    }
    return dbus_message_new_error(request, DBUS_ERROR_UNKNOWN_METHOD, "Power operation unavailable on Quest");
}
}
