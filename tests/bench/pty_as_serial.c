// Preloaded into sigrok-cli so that it takes a pseudo-terminal for a serial
// port: libserialport looks ports up in sysfs and sets modem lines, and a
// pseudo-terminal has neither. Test use only.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

int lstat(const char* path, struct stat* info) {
    static int (*real)(const char*, struct stat*);
    if(!real) real = dlsym(RTLD_NEXT, "lstat");
    return real(strncmp(path, "/sys/class/tty/pts", 18) ? path : "/dev/null", info);
}

ssize_t readlink(const char* path, char* target, size_t size) {
    static ssize_t (*real)(const char*, char*, size_t);
    if(!real) real = dlsym(RTLD_NEXT, "readlink");
    if(strncmp(path, "/sys/class/tty/pts", 18)) return real(path, target, size);
    static const char device[] = "../../../platform/bench";
    const size_t length = sizeof(device) - 1 < size ? sizeof(device) - 1 : size;
    memcpy(target, device, length);
    return length;
}

int ioctl(int fd, unsigned long request, ...) {
    static int (*real)(int, unsigned long, ...);
    if(!real) real = dlsym(RTLD_NEXT, "ioctl");
    va_list args;
    va_start(args, request);
    void* argument = va_arg(args, void*);
    va_end(args);
    switch(request) {
    case TIOCMGET:
        *(int*)argument = 0;
        return 0;
    case TIOCMSET:
    case TIOCMBIS:
    case TIOCMBIC:
        return 0;
    default:
        return real(fd, request, argument);
    }
}
