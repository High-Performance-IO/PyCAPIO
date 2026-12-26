#include "Platform.hpp"

#include <cerrno>
#include <csignal>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <climits>

#include <libproc.h>
#include <sys/proc.h>
#include <sys/proc_info.h>

#include "common/platform.hpp"

namespace {

/// The size of a shared memory object, or -1 if it does not exist
off_t shm_size(const std::string &name) {
    const int fd = shm_open(PosixIpc::name(name).c_str(), O_RDONLY);
    if (fd == -1) {
        return errno == ENOENT ? -1 : 0;
    }
    struct stat info{};
    const int result = fstat(fd, &info);
    close(fd);
    return result == 0 ? info.st_size : 0;
}

} // namespace

bool Platform::shm_exists(const std::string &name) { return shm_size(name) >= 0; }

bool Platform::shm_ready(const std::string &name) { return shm_size(name) > 0; }

bool Platform::server_exists(const std::string &workflow) {
    const int fd = shm_open(PosixIpc::name(workflow).c_str(), O_RDONLY);
    if (fd == -1) {
        return errno != ENOENT;
    }
    // CAPIO writes there the process id of the server, once the object has its size
    struct stat info{};
    pid_t server = 0;
    if (fstat(fd, &info) == 0 && info.st_size >= static_cast<off_t>(sizeof(pid_t))) {
        void *memory = mmap(nullptr, sizeof(pid_t), PROT_READ, MAP_SHARED, fd, 0);
        if (memory != MAP_FAILED) {
            server = *static_cast<const pid_t *>(memory);
            munmap(memory, sizeof(pid_t));
        }
    }
    close(fd);
    return server <= 0 || kill(server, 0) == 0 || errno != ESRCH;
}

void Platform::remove_stale_queue(const std::string &name) {
    shm_unlink(PosixIpc::name(name).c_str());
}

std::string Platform::shared_file(const std::string &name) {
    char directory[PATH_MAX]{};
    const size_t length = confstr(_CS_DARWIN_USER_TEMP_DIR, directory, sizeof(directory));
    return (length > 0 && length <= sizeof(directory) ? directory : "/tmp/") + name;
}

std::string Platform::start_time(const pid_t pid) {
    proc_bsdinfo info{};
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) !=
            static_cast<int>(sizeof(info)) ||
        info.pbi_status == SZOMB) {
        return "";
    }
    return std::to_string(info.pbi_start_tvsec) + "." + std::to_string(info.pbi_start_tvusec);
}

std::map<std::string, std::variant<long, double>>
Platform::own_stat_fields(const struct stat &info) {
    const auto &birth = info.st_birthtimespec;
    return {{"st_flags", static_cast<long>(info.st_flags)},
            {"st_gen", static_cast<long>(info.st_gen)},
            {"st_birthtime", static_cast<double>(birth.tv_sec) + 1e-9 * birth.tv_nsec}};
}

long Platform::name_max(const struct statfs &) { return NAME_MAX; }

#else

bool Platform::shm_exists(const std::string &name) {
    return access(("/dev/shm/" + name).c_str(), F_OK) == 0;
}

bool Platform::shm_ready(const std::string &name) {
    struct stat info{};
    return stat(("/dev/shm/" + name).c_str(), &info) == 0 && info.st_size > 0;
}

bool Platform::server_exists(const std::string &workflow) { return shm_exists(workflow); }

void Platform::remove_stale_queue(const std::string &) {}

std::string Platform::shared_file(const std::string &name) { return "/dev/shm/" + name; }

std::string Platform::start_time(const pid_t pid) {
    std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
    std::string stat;
    std::getline(file, stat);
    const auto name_end = stat.rfind(')'); // the name may have spaces
    if (name_end == std::string::npos) {
        return "";
    }
    std::stringstream fields(stat.substr(name_end + 1));
    std::string field;
    fields >> field;
    if (field == "Z" || field == "X") {
        return "";
    }
    for (int i = 0; i < 19; ++i) {
        fields >> field;
    }
    return field;
}

std::map<std::string, std::variant<long, double>> Platform::own_stat_fields(const struct stat &) {
    return {};
}

long Platform::name_max(const struct statfs &info) { return info.f_namelen; }

#endif
