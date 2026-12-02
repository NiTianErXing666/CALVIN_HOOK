// hook-inject: loads a library into a running Android process and calls one of its
// exports, the way frida-inject does. Root (adb shell) or the same uid (run-as).

#include <android/dlext.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <getopt.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "remote.h"

namespace {

constexpr int kCallTimeoutMs = 15000;
constexpr int kAttachTimeoutMs = 5000;
// The argument string is parked on the hijacked thread's stack, under the 8 KB reserved for calls.
constexpr size_t kMaxArgBytes = 4096;

struct Options {
    pid_t pid = 0;
    std::string name;
    std::string spawn;
    std::string proc;
    bool all = false;
    int wait_seconds = 5;
    int delay_ms = 500;
    std::string lib = "/data/local/tmp/libhook.so";
    std::string entry = "hook_agent_main";
    std::string arg;
    bool direct = false;
    bool list = false;
    bool verbose = false;
};

void Info(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("[+] ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
}

void Error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("[-] ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void Verbose(const Options &opt, const char *fmt, ...) {
    if (!opt.verbose) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("[v] ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
}

void Usage() {
    fputs(
        "usage: hook-inject [options]\n"
        "\n"
        "target\n"
        "  -p, --pid PID         process to inject into\n"
        "  -n, --name NAME       process name (package for apps); first match unless --all\n"
        "  -f, --spawn PACKAGE   start the package, then inject into its process\n"
        "      --proc NAME       process name when it differs from the package (with -f)\n"
        "      --all             every process matching --name\n"
        "      --wait SECONDS    how long to wait for the process (default 5, with -n and -f)\n"
        "      --delay MS        pause between spotting the process and injecting (default 500, -f)\n"
        "payload\n"
        "  -l, --lib PATH        library to load (default /data/local/tmp/libhook.so)\n"
        "  -e, --entry SYMBOL    export to call once loaded (default hook_agent_main, \"-\" for none)\n"
        "  -A, --arg STRING      passed to the entry as its first argument, a const char * (max 4096 bytes)\n"
        "  -d, --direct          plain dlopen(PATH) instead of memfd + android_dlopen_ext\n"
        "other\n"
        "  -s, --ps              list processes and exit\n"
        "  -v, --verbose         print addresses and intermediate steps\n"
        "  -h, --help\n"
        "\n"
        "Needs root (adb shell) or the same uid as the target (run-as <package>).\n",
        stderr);
}

std::string BaseName(const std::string &path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

struct Proc {
    pid_t pid;
    std::string name;
    std::string comm;
};

std::string ReadSmallFile(const std::string &path) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    char buffer[512]{};
    const ssize_t n = read(fd, buffer, sizeof buffer - 1);
    close(fd);
    if (n <= 0) return {};
    buffer[n] = '\0';
    return buffer;  // cmdline is NUL separated: this keeps the first argument only
}

std::vector<Proc> ListProcesses() {
    std::vector<Proc> out;
    DIR *dir = opendir("/proc");
    if (!dir) return out;
    while (const dirent *entry = readdir(dir)) {
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9') continue;
        const pid_t pid = atoi(entry->d_name);
        const std::string root = std::string("/proc/") + entry->d_name;
        Proc proc{pid, ReadSmallFile(root + "/cmdline"), ReadSmallFile(root + "/comm")};
        if (!proc.comm.empty() && proc.comm.back() == '\n') proc.comm.pop_back();
        if (proc.name.empty() && proc.comm.empty()) continue;
        out.push_back(std::move(proc));
    }
    closedir(dir);
    std::sort(out.begin(), out.end(), [](const Proc &a, const Proc &b) { return a.pid < b.pid; });
    return out;
}

std::vector<Proc> FindByName(const std::vector<Proc> &all, const std::string &name) {
    std::vector<Proc> found;
    for (const Proc &proc : all) {
        if (proc.name == name || BaseName(proc.name) == name || proc.comm == name) found.push_back(proc);
    }
    return found;
}

std::vector<Proc> WaitForName(const std::string &name, int seconds) {
    for (int i = 0;; ++i) {
        const std::vector<Proc> found = FindByName(ListProcesses(), name);
        if (!found.empty()) return found;
        if (i >= seconds * 10) return {};
        usleep(100000);
    }
}

constexpr const char *kCmd = "/system/bin/cmd";

// Runs a command and returns what it printed. `cmd` always exits 0, so its words are the status.
std::string Capture(const char *const argv[]) {
    int fds[2];
    if (pipe(fds) != 0) return {};
    const pid_t child = fork();
    if (child == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        execv(kCmd, const_cast<char *const *>(argv));
        _exit(127);
    }
    close(fds[1]);
    std::string output;
    char buffer[2048];
    ssize_t n;
    while ((n = read(fds[0], buffer, sizeof buffer)) > 0) output.append(buffer, static_cast<size_t>(n));
    close(fds[0]);
    int status = 0;
    waitpid(child, &status, 0);
    return output;
}

// Last line that looks like a launcher component, "package/.Activity"; empty when there is none.
std::string ResolveLauncher(const std::string &package) {
    const char *const argv[] = {"cmd", "package", "resolve-activity", "--brief", "-a",
                                "android.intent.action.MAIN", "-c", "android.intent.category.LAUNCHER",
                                package.c_str(), nullptr};
    const std::string output = Capture(argv);
    std::string component;
    size_t start = 0;
    while (start <= output.size()) {
        const size_t end = output.find('\n', start);
        std::string line = output.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find('/') != std::string::npos && line.find(' ') == std::string::npos) component = line;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return component;
}

// Taps the launcher icon. Asking for the package alone does not resolve on every ROM, so the
// activity is looked up first and started by name. `cmd` talks to the activity service
// directly, which works without the app_process environment `am` sets up.
bool LaunchPackage(const std::string &package) {
    const std::string component = ResolveLauncher(package);
    const char *const by_component[] = {"cmd", "activity", "start-activity", "-n", component.c_str(), nullptr};
    const char *const by_package[] = {"cmd",        "activity", "start-activity", "-a",
                                      "android.intent.action.MAIN", "-c", "android.intent.category.LAUNCHER", "-p",
                                      package.c_str(), nullptr};
    const std::string output = component.empty() ? Capture(by_package) : Capture(by_component);
    return output.find("Error:") == std::string::npos;
}

bool Call(remote::Thread &thread, const uint64_t args[8], uint64_t function, uint64_t &result,
          const char *what) {
    if (!thread.Call(function, args, result, kCallTimeoutMs)) {
        Error("%s failed in the target", what);
        return false;
    }
    return true;
}

// Writes `data` into scratch memory; returns its address in the target or 0.
uint64_t Push(pid_t pid, remote::Thread &thread, const void *data, size_t size) {
    const uint64_t address = thread.Scratch(size);
    if (!address) return 0;
    if (!remote::Write(pid, address, data, size)) {
        Error("cannot write at 0x%llx in pid %d", static_cast<unsigned long long>(address), pid);
        return 0;
    }
    return address;
}

std::string RemoteString(pid_t pid, uint64_t address) {
    std::string text;
    char chunk[256];
    while (text.size() < 4096) {
        const size_t got = text.size();
        if (!remote::Read(pid, address + got, chunk, sizeof chunk)) break;
        if (const char *end = static_cast<const char *>(memchr(chunk, '\0', sizeof chunk))) {
            text.append(chunk, end - chunk);
            break;
        }
        text.append(chunk, sizeof chunk);
    }
    return text;
}

// Hands the payload to the target's descriptor from inside the target: the bytes are staged in
// a scratch mapping and written by the target itself. Reopening /proc/<pid>/fd/N would need the
// target's own SELinux blessing, which run-as does not have.
bool SendToDescriptor(pid_t pid, remote::Thread &thread, int fd, const std::string &path, uint64_t mmap,
                      uint64_t write_function, uint64_t munmap) {
    const int source = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (source < 0) {
        Error("%s: %s", path.c_str(), strerror(errno));
        return false;
    }
    struct stat info {};
    if (fstat(source, &info) != 0 || info.st_size <= 0) {
        Error("%s: %s", path.c_str(), strerror(errno));
        close(source);
        return false;
    }
    const uint64_t size = static_cast<uint64_t>(info.st_size);
    // mmap(0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)
    const uint64_t map_args[8] = {0, size, 3, 0x22, ~uint64_t(0), 0};
    uint64_t buffer = 0;
    if (!Call(thread, map_args, mmap, buffer, "mmap") || buffer == ~uint64_t(0)) {
        Error("mmap in the target failed");
        close(source);
        return false;
    }
    bool ok = true;
    std::vector<char> bytes(1u << 16);
    for (uint64_t sent = 0; sent < size && ok;) {
        const size_t amount = static_cast<size_t>(std::min<uint64_t>(bytes.size(), size - sent));
        const ssize_t n = read(source, bytes.data(), amount);
        if (n <= 0) {
            Error("read %s: %s", path.c_str(), strerror(errno));
            ok = false;
            break;
        }
        if (!remote::Write(pid, buffer, bytes.data(), static_cast<size_t>(n))) {
            Error("cannot stage the payload at 0x%llx in pid %d", static_cast<unsigned long long>(buffer),
                  pid);
            ok = false;
            break;
        }
        const uint64_t write_args[8] = {static_cast<uint64_t>(fd), buffer, static_cast<uint64_t>(n)};
        uint64_t written = 0;
        if (!Call(thread, write_args, write_function, written, "write") ||
            written != static_cast<uint64_t>(n)) {
            Error("the target could not write its payload (fd %d)", fd);
            ok = false;
            break;
        }
        sent += static_cast<uint64_t>(n);
    }
    const uint64_t unmap_args[8] = {buffer, size};
    uint64_t ignored = 0;
    Call(thread, unmap_args, munmap, ignored, "munmap");
    close(source);
    return ok;
}

void ReportDlError(pid_t pid, remote::Thread &thread, uint64_t dlerror_address) {
    if (!dlerror_address) return;
    uint64_t text = 0;
    const uint64_t args[8] = {};
    // Consumes the pending error, so it must come right after the failed call.
    if (thread.Call(dlerror_address, args, text, kCallTimeoutMs) && text) {
        Error("linker: %s", RemoteString(pid, text).c_str());
    }
}

bool Inject(pid_t pid, const Options &opt) {
    // The public dlopen/dlsym are not in any ELF's symbol table: libc only references them and
    // the linker hands them out at run time. Its own exports carry the __loader_ prefix and take
    // one extra argument, the caller address (null = default namespace).
    const uint64_t linker = remote::CodeBase(pid, "linker64", "__loader_android_dlopen_ext");
    if (!linker) {
        Error("pid %d: linker64 is not mapped", pid);
        return false;
    }
    const uint64_t dlopen_ext = remote::Symbol(pid, linker, "__loader_android_dlopen_ext");
    const uint64_t dlsym_address = remote::Symbol(pid, linker, "__loader_dlsym");
    const uint64_t dlerror_address = remote::Symbol(pid, linker, "__loader_dlerror");
    const uint64_t dlopen = remote::Symbol(pid, linker, "__loader_dlopen");
    uint64_t memfd_create = 0;
    uint64_t mmap = 0;
    uint64_t write_function = 0;
    uint64_t munmap = 0;
    if (const uint64_t libc = remote::CodeBase(pid, "libc.so", "write")) {
        memfd_create = remote::Symbol(pid, libc, "memfd_create");
        mmap = remote::Symbol(pid, libc, "mmap");
        write_function = remote::Symbol(pid, libc, "write");
        munmap = remote::Symbol(pid, libc, "munmap");
    }
    const bool via_fd = !opt.direct && dlopen_ext && memfd_create && mmap && write_function && munmap;
    if (!via_fd && !dlopen) {
        Error("pid %d: neither __loader_android_dlopen_ext+memfd_create nor __loader_dlopen", pid);
        return false;
    }
    Verbose(opt, "pid %d: linker64 0x%llx, dlopen_ext 0x%llx, dlsym 0x%llx, memfd_create 0x%llx", pid,
            static_cast<unsigned long long>(linker), static_cast<unsigned long long>(dlopen_ext),
            static_cast<unsigned long long>(dlsym_address),
            static_cast<unsigned long long>(memfd_create));

    remote::Thread thread(pid);
    if (!thread.Attach(kAttachTimeoutMs)) {
        Error("pid %d: cannot attach (need root, or the same uid through run-as)", pid);
        return false;
    }
    bool ok = false;
    uint64_t handle = 0;
    uint64_t entry_args[8] = {};
    const std::string soname = BaseName(opt.lib);
    do {
        if (opt.arg.size() > kMaxArgBytes) {
            Error("--arg is %zu bytes, the limit is %zu", opt.arg.size(), kMaxArgBytes);
            break;
        }
        if (via_fd) {
            // Named after the payload so that /proc/<pid>/maps shows what was loaded.
            const uint64_t memfd_name = Push(pid, thread, soname.c_str(), soname.size() + 1);
            uint64_t fd = 0;
            if (!memfd_name) break;
            const uint64_t memfd_args[8] = {memfd_name, 0};
            if (!Call(thread, memfd_args, memfd_create, fd, "memfd_create")) break;
            if (static_cast<int64_t>(fd) < 0) {
                Error("memfd_create in the target returned %d", static_cast<int>(fd));
                break;
            }
            if (!SendToDescriptor(pid, thread, static_cast<int>(fd), opt.lib, mmap, write_function,
                                   munmap))
                break;
            const uint64_t name = Push(pid, thread, soname.c_str(), soname.size() + 1);
            android_dlextinfo ext{};
            ext.flags = ANDROID_DLEXT_USE_LIBRARY_FD;
            ext.library_fd = static_cast<int>(fd);
            const uint64_t extinfo = Push(pid, thread, &ext, sizeof ext);
            if (!name || !extinfo) break;
            const uint64_t args[8] = {name, RTLD_NOW, extinfo, 0};
            if (!Call(thread, args, dlopen_ext, handle, "android_dlopen_ext")) break;
            Verbose(opt, "payload is target fd %d, handle 0x%llx", static_cast<int>(fd),
                    static_cast<unsigned long long>(handle));
        } else {
            const uint64_t path = Push(pid, thread, opt.lib.c_str(), opt.lib.size() + 1);
            if (!path) break;
            const uint64_t args[8] = {path, RTLD_NOW, 0};
            if (!Call(thread, args, dlopen, handle, "dlopen")) break;
            Verbose(opt, "dlopen handle 0x%llx", static_cast<unsigned long long>(handle));
        }
        if (!handle) {
            ReportDlError(pid, thread, dlerror_address);
            Error("%s: the linker refused %s", soname.c_str(), opt.lib.c_str());
            break;
        }
        Info("loaded %s into pid %d (%s)", soname.c_str(), pid,
             via_fd ? "memfd + android_dlopen_ext" : "dlopen");
        if (opt.entry != "-") {
            if (!dlsym_address) {
                Error("no __loader_dlsym in linker64");
                break;
            }
            const uint64_t entry_name = Push(pid, thread, opt.entry.c_str(), opt.entry.size() + 1);
            if (!entry_name) break;
            const uint64_t args[8] = {handle, entry_name, 0};
            uint64_t entry = 0;
            if (!Call(thread, args, dlsym_address, entry, "dlsym")) break;
            if (!entry) {
                ReportDlError(pid, thread, dlerror_address);
                Error("%s does not export %s", soname.c_str(), opt.entry.c_str());
                break;
            }
            // An entry declared without parameters ignores the extra x0, so passing 0 or the
            // argument is the same call for hook_agent_main.
            if (!opt.arg.empty()) {
                entry_args[0] = Push(pid, thread, opt.arg.c_str(), opt.arg.size() + 1);
                if (!entry_args[0]) break;
            }
            uint64_t result = 0;
            if (!Call(thread, entry_args, entry, result, opt.entry.c_str())) break;
            Info("%s() returned %lld", opt.entry.c_str(), static_cast<long long>(result));
        }
        ok = true;
    } while (false);
    thread.Detach();
    if (ok) Info("detached from pid %d", pid);
    return ok;
}

bool InjectAll(std::vector<Proc> targets, const Options &opt) {
    bool ok = true;
    for (const Proc &proc : targets) {
        Info("target %d (%s)", proc.pid, proc.name.empty() ? proc.comm.c_str() : proc.name.c_str());
        ok = Inject(proc.pid, opt) && ok;
    }
    return ok;
}

}  // namespace

int main(int argc, char **argv) {
    Options opt;
    enum { kProc = 0x100, kDelay };
    static const option long_options[] = {
        {"pid", required_argument, nullptr, 'p'},      {"name", required_argument, nullptr, 'n'},
        {"spawn", required_argument, nullptr, 'f'},    {"proc", required_argument, nullptr, kProc},
        {"all", no_argument, nullptr, 'a'},            {"wait", required_argument, nullptr, 'w'},
        {"delay", required_argument, nullptr, kDelay}, {"lib", required_argument, nullptr, 'l'},
        {"entry", required_argument, nullptr, 'e'},    {"arg", required_argument, nullptr, 'A'},
        {"direct", no_argument, nullptr, 'd'},         {"ps", no_argument, nullptr, 's'},
        {"verbose", no_argument, nullptr, 'v'},        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0},
    };
    for (;;) {
        const int c = getopt_long(argc, argv, "p:n:f:aw:l:e:A:dsvh", long_options, nullptr);
        if (c < 0) break;
        switch (c) {
            case 'p': opt.pid = static_cast<pid_t>(atoi(optarg)); break;
            case 'n': opt.name = optarg; break;
            case 'f': opt.spawn = optarg; break;
            case kProc: opt.proc = optarg; break;
            case 'a': opt.all = true; break;
            case 'w': opt.wait_seconds = std::max(1, atoi(optarg)); break;
            case kDelay: opt.delay_ms = std::max(0, atoi(optarg)); break;
            case 'l': opt.lib = optarg; break;
            case 'e': opt.entry = optarg; break;
            case 'A': opt.arg = optarg; break;
            case 'd': opt.direct = true; break;
            case 's': opt.list = true; break;
            case 'v': opt.verbose = true; break;
            case 'h': Usage(); return 0;
            default: Usage(); return 1;
        }
    }
    if (optind < argc) {
        Error("unexpected argument %s", argv[optind]);
        Usage();
        return 1;
    }

    remote::SetVerbose(opt.verbose);
    if (opt.list) {
        for (const Proc &proc : ListProcesses()) {
            const std::string &name = proc.name.empty() ? proc.comm : proc.name;
            printf("%5d  %s\n", proc.pid, name.c_str());
        }
        return 0;
    }

    if (!opt.spawn.empty()) {
        if (!LaunchPackage(opt.spawn)) {
            Error("could not start %s (no launcher activity, or not run from adb shell / root)",
                 opt.spawn.c_str());
            return 2;
        }
        const std::string wanted = opt.proc.empty() ? opt.spawn : opt.proc;
        const std::vector<Proc> found = WaitForName(wanted, opt.wait_seconds);
        if (found.empty()) {
            Error("%s did not show up in %d s", wanted.c_str(), opt.wait_seconds);
            return 2;
        }
        opt.pid = found.front().pid;
        Info("%s is pid %d", wanted.c_str(), opt.pid);
        usleep(static_cast<useconds_t>(opt.delay_ms) * 1000);
    } else if (opt.pid == 0 && !opt.name.empty()) {
        const std::vector<Proc> found = WaitForName(opt.name, opt.wait_seconds);
        if (found.empty()) {
            Error("no process named %s", opt.name.c_str());
            return 2;
        }
        if (opt.all) return InjectAll(found, opt) ? 0 : 2;
        opt.pid = found.front().pid;
    }

    if (opt.pid <= 0) {
        Usage();
        return 1;
    }
    return Inject(opt.pid, opt) ? 0 : 2;
}
