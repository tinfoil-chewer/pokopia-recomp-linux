// SPDX-License-Identifier: GPL-3.0-or-later
// Android-port retention policy, not recovered Horizon expiry/removal semantics.
#ifndef _WIN32
#include "services_internal.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <new>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace nxrt::services {
namespace {
constexpr uint64_t kBudget = 64 * 1024 * 1024;
constexpr uint64_t kMagic = 0x314345525443454eULL; // NECTREC1, little endian
constexpr uint32_t kVersion = 1, kResultMask = 0x3fffff;
constexpr size_t kHeader = 32, kFrame = 16, kChecksum = 8;
const std::vector<uint8_t> kFormat{'N','X','E','C','T','X',0,0,1,0,0,0,0,0,0,0};

struct Fd {
    int value;
    explicit Fd(int fd = -1) : value(fd) {}
    ~Fd() { if (value >= 0) ::close(value); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
uint64_t get(const std::vector<uint8_t>& bytes, size_t at, size_t width) {
    uint64_t result = 0;
    for (size_t i = 0; i < width; ++i) result |= uint64_t{bytes[at + i]} << (8 * i);
    return result;
}
void set(std::vector<uint8_t>& bytes, size_t at, uint64_t value, size_t width) {
    for (size_t i = 0; i < width; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
uint64_t checksum(const std::vector<uint8_t>& bytes, size_t size) {
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 1099511628211ULL;
    return hash;
}
bool io_error(const char* operation) {
    const int error = errno;
    NXLOG_E("ectx", "%s failed: %s (%d); no successful submission", operation, std::strerror(error), error);
    return false;
}
std::string record_name(uint32_t descriptor) { return std::to_string(descriptor) + ".ctx"; }
bool pending_name(const std::string& name) {
    constexpr size_t prefix = 9; // .pending-
    if (name.compare(0, prefix, ".pending-") || name.size() == prefix) return false;
    for (size_t i = prefix; i < name.size(); ++i)
        if ((name[i] < '0' || name[i] > '9') && name[i] != '-') return false;
    return true;
}
bool private_file(const struct stat& st) {
    return S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 0077);
}

class Registry {
public:
    Fd directory;
    std::mutex mutex;
    struct Record { uint64_t size = 0; uint32_t result = 0; };
    std::array<Record, 512> records{};
    uint64_t used = 0;
    bool healthy = true;

    bool read(const std::string& name, std::vector<uint8_t>& bytes) {
        Fd file(openat(directory.value, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
        if (file.value < 0) return io_error("open retained record");
        struct stat st{};
        if (fstat(file.value, &st)) return io_error("stat retained record");
        if (!private_file(st) || st.st_size < 0 || uint64_t(st.st_size) > kBudget) {
            NXLOG_E("ectx", "invalid private record permissions/type/size: %s", name.c_str());
            return false;
        }
        bytes.resize(static_cast<size_t>(st.st_size));
        size_t at = 0;
        while (at < bytes.size()) {
            const auto count = ::read(file.value, bytes.data() + at, bytes.size() - at);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) {
                if (!count) errno = EIO;
                return io_error("read retained record");
            }
            at += static_cast<size_t>(count);
        }
        return true;
    }
    bool validate(const std::vector<uint8_t>& bytes, uint32_t descriptor, Record& record) {
        if (bytes.size() < kHeader + kFrame + kChecksum || get(bytes, 0, 8) != kMagic ||
            get(bytes, 8, 4) != kVersion || get(bytes, 12, 4) != descriptor ||
            get(bytes, 24, 8) != bytes.size() - kHeader - kChecksum ||
            get(bytes, bytes.size() - kChecksum, 8) != checksum(bytes, bytes.size() - kChecksum))
            return false;
        const auto count = get(bytes, 20, 4);
        if (!count || count > (bytes.size() - kHeader - kChecksum) / kFrame) return false;
        size_t at = kHeader;
        uint32_t result = static_cast<uint32_t>(get(bytes, 16, 4));
        for (uint64_t i = 0; i < count; ++i) {
            if (bytes.size() - kChecksum - at < kFrame) return false;
            if (!i && (get(bytes, at, 4) != result || get(bytes, at + 4, 4) != result)) return false;
            result = static_cast<uint32_t>(get(bytes, at + 4, 4));
            const auto size = get(bytes, at + 8, 8);
            at += kFrame;
            if (size > bytes.size() - kChecksum - at) return false;
            at += static_cast<size_t>(size);
        }
        if (at != bytes.size() - kChecksum) return false;
        record = {bytes.size(), result};
        return true;
    }
    bool persist(const std::string& name, const std::vector<uint8_t>& bytes, bool create) {
        static std::atomic<uint64_t> sequence{0};
        std::string temporary;
        int opened = -1;
        for (unsigned attempt = 0; attempt < 512; ++attempt) {
            temporary = ".pending-" + std::to_string(getpid()) + "-" + std::to_string(++sequence);
            opened = openat(directory.value, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (opened >= 0 || errno != EEXIST) break;
        }
        if (opened < 0) return io_error("create pending record");
        Fd file(opened);
        bool ok = true;
        size_t at = 0;
        while (at < bytes.size()) {
            const auto count = write(file.value, bytes.data() + at, bytes.size() - at);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) { if (!count) errno = EIO; ok = io_error("write pending record"); break; }
            at += static_cast<size_t>(count);
        }
        if (ok && fsync(file.value)) ok = io_error("sync pending record");
        const int fd = file.value;
        file.value = -1;
        if (::close(fd)) { io_error("close pending record"); ok = false; }
        if (ok) {
            // A new descriptor must never overwrite an unexpected file.
            const int result = create
                ? static_cast<int>(syscall(SYS_renameat2, directory.value, temporary.c_str(),
                                           directory.value, name.c_str(), 1 /* RENAME_NOREPLACE */))
                : renameat(directory.value, temporary.c_str(), directory.value, name.c_str());
            if (result) ok = io_error("publish retained record");
        }
        if (!ok) {
            if (unlinkat(directory.value, temporary.c_str(), 0) && errno != ENOENT) io_error("remove uncommitted staging file");
            return false;
        }
        if (fsync(directory.value)) {
            healthy = false; // Publication happened, but its durability is unknown. Never reuse this slot.
            return io_error("sync retained directory");
        }
        return true;
    }
    bool initialize(const std::string& path) {
        const std::filesystem::path target(path);
        if (!target.is_absolute() || target.filename().empty() || target.filename() == "." || target.filename() == "..") {
            NXLOG_E("ectx", "an explicit absolute app-private directory is required");
            return false;
        }
        Fd parent(open(target.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (parent.value < 0) return io_error("open app-private parent");
        if (mkdirat(parent.value, target.filename().c_str(), 0700) && errno != EEXIST) return io_error("create retained directory");
        directory.value = openat(parent.value, target.filename().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (directory.value < 0) return io_error("open retained directory");
        struct stat st{};
        if (fstat(directory.value, &st)) return io_error("stat retained directory");
        if (st.st_uid != geteuid() || (st.st_mode & 0077)) {
            NXLOG_E("ectx", "retained directory is not owner-private");
            return false;
        }
        if (flock(directory.value, LOCK_EX | LOCK_NB)) return io_error("lock retained directory");
        if (fsync(parent.value)) return io_error("sync retained directory parent");
        const int scan_fd = fcntl(directory.value, F_DUPFD_CLOEXEC, 0);
        if (scan_fd < 0) return io_error("duplicate retained directory");
        std::unique_ptr<DIR, int(*)(DIR*)> scan(fdopendir(scan_fd), closedir);
        if (!scan) { ::close(scan_fd); return io_error("scan retained directory"); }
        bool ok = true, format = false;
        errno = 0;
        while (const auto* entry = readdir(scan.get())) {
            const std::string name(entry->d_name);
            if (name == "." || name == "..") continue;
            if (pending_name(name)) {
                if (fstatat(directory.value, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) || !private_file(st)) {
                    NXLOG_E("ectx", "invalid uncommitted staging entry");
                    ok = false;
                    break;
                }
                continue; // An unpublished crash remnant is never a committed record or an empty replacement.
            }
            std::vector<uint8_t> bytes;
            if (name == "format") {
                if (!read(name, bytes) || bytes != kFormat) {
                    NXLOG_E("ectx", "unknown/corrupt registry format; refusing to reset it");
                    ok = false;
                    break;
                }
                format = true;
            } else {
                uint32_t descriptor = 0;
                for (uint32_t i = 1; i < records.size(); ++i) if (name == record_name(i)) { descriptor = i; break; }
                if (!descriptor || !read(name, bytes) || !validate(bytes, descriptor, records[descriptor]) ||
                    bytes.size() > kBudget - used) {
                    NXLOG_E("ectx", "unknown/corrupt/over-budget retained record; refusing to reset it");
                    ok = false;
                    break;
                }
                used += bytes.size();
            }
            errno = 0;
        }
        const int scan_error = errno;
        if (closedir(scan.release())) ok = io_error("close directory scan");
        if (scan_error) { errno = scan_error; io_error("read retained directory"); ok = false; }
        if (!ok) return false;
        if (!format && used) { NXLOG_E("ectx", "retained records have no format manifest"); return false; }
        if (!format && !persist("format", kFormat, true)) return false;
        NXLOG_I("ectx", "opened private persistent registry (%llu committed bytes); no eviction or ID reuse",
                static_cast<unsigned long long>(used));
        return true;
    }
    uint32_t submit(ipc::Request& req, ipc::Response& rsp, bool* completed) {
        const bool initial = completed != nullptr;
        if (req.tipc || req.in_size < (initial ? 4u : 12u) || req.a.size() != 1 || !req.x.empty() ||
            !req.b.empty() || !req.c.empty() || !req.w.empty() || !req.in_copy.empty() || !req.in_move.empty() ||
            !req.in_services.empty()) {
            NXLOG_W("ectx", "invalid submission wire arguments");
            return kernel::kInvalidCombination;
        }
        const auto input = req.a[0];
        std::lock_guard lock(mutex);
        if (!healthy || (initial && *completed)) {
            NXLOG_W("ectx", "registry unavailable or registrar already completed");
            return kernel::kInvalidState;
        }
        uint32_t descriptor = initial ? 1 : req.arg<uint32_t>(0);
        if (initial) while (descriptor < records.size() && records[descriptor].size) ++descriptor;
        if (descriptor >= records.size() || !descriptor) {
            NXLOG_W("ectx", "descriptor slots exhausted or invalid");
            return initial ? kernel::kOutOfResource : kernel::kOutOfRange;
        }
        auto& record = records[descriptor];
        const uint32_t previous = req.arg<uint32_t>(initial ? 0 : 4);
        const uint32_t current = initial ? previous : req.arg<uint32_t>(8);
        if (!initial && !record.size) {
            NXLOG_W("ectx", "unknown descriptor/result pair");
            return kernel::kInvalidState;
        }
        const uint64_t overhead = initial ? kHeader + kFrame + kChecksum : kFrame;
        if (input.size > kBudget - used || overhead > kBudget - used - input.size) {
            NXLOG_W("ectx", "committed-record byte budget exhausted");
            return kernel::kOutOfResource;
        }
        if (input.size && (!input.addr || !mem::is_mapped(input.addr, input.size))) {
            NXLOG_W("ectx", "input is not a readable guest mapping");
            return kernel::kInvalidAddress;
        }
        std::vector<uint8_t> bytes;
        const std::string name = record_name(descriptor);
        uint32_t count = 0;
        if (initial) {
            rsp.out.reserve(rsp.out.size() + sizeof(descriptor));
            bytes.resize(kHeader);
            set(bytes, 0, kMagic, 8);
            set(bytes, 8, kVersion, 4);
            set(bytes, 12, descriptor, 4);
            set(bytes, 16, previous, 4);
        } else {
            Record verified;
            if (!read(name, bytes) || !validate(bytes, descriptor, verified) ||
                verified.size != record.size || verified.result != record.result) {
                healthy = false;
                NXLOG_E("ectx", "retained record changed/corrupted; no overwrite");
                return kernel::kInvalidState;
            }
            count = static_cast<uint32_t>(get(bytes, 20, 4));
            bool known_result = false;
            for (size_t at = kHeader; at < bytes.size() - kChecksum;) {
                if (!((get(bytes, at, 4) ^ previous) & kResultMask) ||
                    !((get(bytes, at + 4, 4) ^ previous) & kResultMask)) known_result = true;
                at += kFrame + static_cast<size_t>(get(bytes, at + 8, 8));
            }
            if (!known_result) {
                NXLOG_W("ectx", "initial-original Result is not in this descriptor's retained history");
                return kernel::kInvalidState;
            }
            bytes.resize(bytes.size() - kChecksum);
        }
        const size_t frame = bytes.size();
        bytes.resize(frame + kFrame + static_cast<size_t>(input.size) + kChecksum);
        set(bytes, frame, previous, 4);
        set(bytes, frame + 4, current, 4);
        set(bytes, frame + 8, input.size, 8);
        if (input.size) std::memcpy(bytes.data() + frame + kFrame, buf_ptr(input), static_cast<size_t>(input.size));
        set(bytes, 20, uint64_t{count} + 1, 4);
        set(bytes, 24, bytes.size() - kHeader - kChecksum, 8);
        set(bytes, bytes.size() - kChecksum, checksum(bytes, bytes.size() - kChecksum), kChecksum);
        if (!persist(name, bytes, initial)) return kernel::kInvalidState;
        used += bytes.size() - record.size;
        record = {bytes.size(), current};
        if (initial) { *completed = true; rsp.push<uint32_t>(descriptor); }
        NXLOG_D("ectx", "persisted descriptor %u submission %u (%llu bytes); caller storage no longer referenced",
                descriptor, count + 1, static_cast<unsigned long long>(input.size));
        return 0;
    }
};

template<class Fn> uint32_t allocated(Fn&& fn) {
    try { return fn(); }
    catch (const std::bad_alloc&) {
        NXLOG_E("ectx", "allocation failed; no successful submission");
        return kernel::kOutOfMemory;
    }
}
std::shared_ptr<ipc::Service> writer(const std::shared_ptr<Registry>& store) {
    return make_iface("IWriterForApplication", [store](ipc::Service& service) {
        service.add_cmd(0, "CreateContextRegistrar", [store](ipc::Request& req, ipc::Response& rsp) {
            if (req.tipc || !req.a.empty() || !req.b.empty() || !req.w.empty() || !req.x.empty() || !req.c.empty() ||
                !req.in_copy.empty() || !req.in_move.empty() || !req.in_services.empty()) {
                NXLOG_W("ectx", "invalid registrar creation arguments");
                return kernel::kInvalidCombination;
            }
            return allocated([&]() -> uint32_t {
                rsp.push_object(make_iface("IContextRegistrar", [store](ipc::Service& registrar) {
                    registrar.add_cmd(0, "Complete", [store, completed = false](ipc::Request& req, ipc::Response& out) mutable {
                        return allocated([&] { return store->submit(req, out, &completed); });
                    });
                }));
                return 0;
            });
        });
        service.add_cmd(1, "CommitContext", [store](ipc::Request& req, ipc::Response& rsp) {
            return allocated([&] { return store->submit(req, rsp, nullptr); });
        });
    });
}
}
bool register_error_context_service(const std::string& directory) {
    try {
        auto store = std::make_shared<Registry>();
        if (!store->initialize(directory)) return false;
        add("ectx:aw", [store] { return writer(store); });
        return true;
    } catch (const std::bad_alloc&) {
        NXLOG_E("ectx", "registry initialization allocation failed");
        return false;
    }
}
}
#endif
