// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _WIN32
#include "nxrt/synthetic_save.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "services_internal.h"
#include "fs_volume.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace nxrt::services {
namespace {
using ipc::Request;
using ipc::Response;
using ipc::Service;
namespace rc = fs::rc;
constexpr size_t max_path = 0x300;
// One durable bundle per dedicated directory. The synthetic fs-test store and the opt-in account
// save namespace share this engine and differ only in limits, names and bundle magic.
struct Format {
    uint64_t capacity;
    size_t max_entries;
    std::array<uint8_t, 16> magic;
    std::string label, bundle, pending, lock, meta;   // meta: an extra private file the root may hold
};
const Format& synthetic_format() {
    static const Format format{1024 * 1024, 128,
        {'N','X','R','T','-','S','Y','N','T','H','-','S','A','V','E',1}, "synthetic v1",
        "synthetic-v1.bundle", "synthetic-v1.pending", "synthetic-v1.lock", ""};
    return format;
}
struct Fd {
    int n = -1;
    explicit Fd(int value = -1) : n(value) {}
    ~Fd() { if (n >= 0) ::close(n); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
[[noreturn]] void fail(const char* step) {
    throw std::runtime_error(std::string("save store: ") + step);
}
[[noreturn]] void fail(const std::string& step) { fail(step.c_str()); }
[[noreturn]] void fail_errno(const char* step) {
    const int code = errno;
    throw std::runtime_error(std::string("save store: ") + step
        + " (errno=" + std::to_string(code) + ": " + std::strerror(code) + ")");
}
bool private_stat(const struct stat& st, bool directory) {
    return (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode))
        && st.st_uid == geteuid() && !(st.st_mode & 0077)
        && (directory || st.st_nlink == 1);
}
bool valid_path(const std::string& path) {
    if (path.empty() || path[0] != '/' || path.size() > max_path) return false;
    if (path == "/") return true;
    size_t start = 1;
    for (size_t i = 1; i <= path.size(); ++i) {
        if (i != path.size() && path[i] != '/') {
            if (static_cast<unsigned char>(path[i]) < 32 || path[i] == '\\'
                || static_cast<unsigned char>(path[i]) == 127) return false;
            continue;
        }
        const auto component = path.substr(start, i - start);
        if (component.empty() || component == "." || component == ".." || component.size() > 255) return false;
        start = i + 1;
    }
    return true;
}
std::string parent(const std::string& p) {
    const auto at = p.rfind('/');
    return at == 0 ? "/" : p.substr(0, at);
}
bool child(const std::string& path, const std::string& dir) {
    return path != dir && (dir == "/" || path.starts_with(dir + "/"));
}
uint64_t checksum(const uint8_t* p, size_t n) {
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < n; ++i) hash = (hash ^ p[i]) * 1099511628211ull;
    return hash;
}
void put(std::vector<uint8_t>& out, uint64_t v, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
struct Node { bool dir; std::vector<uint8_t> data; };
// Only the format's own private names may exist in a dedicated root; anything else fails closed.
void inspect_root(int root, const Format& format) {
    struct stat st{};
    if (fstat(root, &st)) fail_errno("stat private root");
    if (!private_stat(st, true)) fail("root is no longer private");
    Fd scan(openat(root, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (scan.n < 0) fail_errno("open root for validation");
    DIR* dir = fdopendir(dup(scan.n));
    if (!dir) fail("list root");
    bool bad = false;
    errno = 0;
    while (auto* entry = readdir(dir)) {
        const std::string name(entry->d_name);
        if (name == "." || name == "..") continue;
        const bool known = name == format.bundle || name == format.lock || (!format.meta.empty() && name == format.meta);
        if (!known || fstatat(root, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) ||
            !private_stat(st, false) || (name == format.lock && st.st_size != 0)) {
            bad = true;
            break;
        }
    }
    const int scan_error = errno;
    closedir(dir);
    if (bad || scan_error) fail("unknown, unsafe or unfinished state in dedicated root");
}
struct Store {
    Fd root, lock;
    const Format format;
    std::shared_ptr<void> owner;   // a namespace store keeps its namespace, and so the root lock, alive
    std::mutex mu;
    std::map<std::string, std::shared_ptr<Node>> tree;
    bool poisoned = false, existed = false;
    uint64_t used() const {
        uint64_t n = 0;
        for (const auto& [p, node] : tree) { (void)p; n += node->data.size(); }
        return n;
    }
    void inspect() const { inspect_root(root.n, format); }
    // Namespace store: the namespace already opened, validated and locked this root; the store keeps its own duplicate.
    Store(int namespace_root, Format f, std::shared_ptr<void> keep)
        : root(fcntl(namespace_root, F_DUPFD_CLOEXEC, 0)), format(std::move(f)), owner(std::move(keep)) {
        if (root.n < 0) fail_errno("duplicate namespace root");
        inspect();
        load();
    }
    // Synthetic fs-test store: walks and creates its dedicated root and takes its own lock.
    explicit Store(const std::string& directory) : format(synthetic_format()) {
        if (!valid_path(directory) || directory == "/") fail("explicit absolute normalized root required");
        Fd current(open("/", O_PATH | O_DIRECTORY | O_CLOEXEC));
        if (current.n < 0) fail_errno("open root anchor");
        size_t start = 1;
        while (start < directory.size()) {
            auto end = directory.find('/', start);
            if (end == std::string::npos) end = directory.size();
            const auto part = directory.substr(start, end - start);
            const bool final = end == directory.size();
            bool created = false;
            if (final && mkdirat(current.n, part.c_str(), 0700)) {
                if (errno != EEXIST) fail_errno("create dedicated private root");
            } else if (final) {
                created = true;
            }
            const int next = openat(current.n, part.c_str(),
                (final ? O_RDONLY : O_PATH) | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (next < 0) fail_errno("open explicit root without symlinks");
            Fd next_fd(next);
            struct stat component{};
            if (fstat(next, &component)) fail_errno("stat explicit root component");
            if (!S_ISDIR(component.st_mode)) fail("non-directory root component");
            if (created) {
                Fd parent_fd(openat(current.n, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
                if (parent_fd.n < 0) fail_errno("open parent for dedicated root creation");
                if (fsync(parent_fd.n)) fail_errno("persist dedicated root creation");
            }
            ::close(current.n);
            current.n = next;
            next_fd.n = -1;
            start = end + 1;
        }
        root.n = current.n;
        current.n = -1;
        inspect();
        lock.n = openat(root.n, format.lock.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
        struct stat st{};
        if (lock.n < 0 || fstat(lock.n, &st) || !private_stat(st, false) || st.st_size != 0)
            fail("unsafe lock");
        if (flock(lock.n, LOCK_EX | LOCK_NB)) fail("exclusive process lock unavailable");
        inspect();
        load();
    }
    void load() {
        const auto capacity = format.capacity;
        const auto& magic = format.magic;
        struct stat st{};
        tree["/"] = std::make_shared<Node>(Node{true, {}});
        Fd in(openat(root.n, format.bundle.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (in.n < 0) {
            if (errno == ENOENT) return;
            fail("open bundle");
        }
        existed = true;
        if (fstat(in.n, &st) || !private_stat(st, false) || st.st_size < 28 ||
            static_cast<uint64_t>(st.st_size) > capacity + format.max_entries * (max_path + 16) + 32)
            fail("unsafe or oversized bundle");
        std::vector<uint8_t> bytes(static_cast<size_t>(st.st_size));
        size_t pos = 0;
        while (pos < bytes.size()) {
            // Identify the format's header before reading the rest of a
            // pre-existing file, even when its filename and metadata are safe.
            const auto limit = pos < magic.size() ? magic.size() : bytes.size();
            auto n = ::read(in.n, bytes.data() + pos, limit - pos);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) fail("read bundle");
            pos += static_cast<size_t>(n);
            if (pos == magic.size() && !std::equal(magic.begin(), magic.end(), bytes.begin()))
                fail("not a " + format.label + " bundle");
        }
        pos = 0;
        auto take = [&](unsigned count) {
            if (pos + count > bytes.size() - 8) fail("truncated bundle");
            uint64_t v = 0;
            for (unsigned i = 0; i < count; ++i) v |= uint64_t(bytes[pos++]) << (8 * i);
            return v;
        };
        uint64_t expected = 0;
        for (unsigned i = 0; i < 8; ++i) expected |= uint64_t(bytes[bytes.size() - 8 + i]) << (8 * i);
        if (expected != checksum(bytes.data(), bytes.size() - 8)) fail("bundle checksum mismatch");
        pos = magic.size();
        const auto count = take(4);
        if (count > format.max_entries) fail("bundle entry limit");
        std::string previous;
        for (uint64_t i = 0; i < count; ++i) {
            const auto kind = take(1), len = take(2), size = take(8);
            if (kind > 1 || !len || len > max_path || size > capacity || (kind == 0 && size))
                fail("invalid bundle entry");
            if (len + size > bytes.size() - 8 - pos) fail("truncated bundle entry");
            std::string path(reinterpret_cast<const char*>(bytes.data() + pos), len);
            pos += len;
            if (!valid_path(path) || path.find('\0') != std::string::npos || path == "/" || path <= previous
                || !tree.contains(parent(path)) || !tree.at(parent(path))->dir)
                fail("invalid bundle tree");
            previous = path;
            auto node = std::make_shared<Node>(Node{kind == 0, {}});
            node->data.assign(bytes.begin() + pos, bytes.begin() + pos + size);
            pos += size;
            tree.emplace(path, std::move(node));
            if (used() > capacity) fail("bundle capacity exceeded");
        }
        if (pos != bytes.size() - 8) fail("trailing bundle bytes");
    }
    uint32_t commit() {
        if (poisoned) return rc::kGenericFailure;
        try {
            inspect();
        } catch (const std::runtime_error& error) {
            NXLOG_E("fs.synthetic", "commit validation failed: %s", error.what());
            return rc::kGenericFailure;
        }
        std::vector<uint8_t> bytes(format.magic.begin(), format.magic.end());
        put(bytes, tree.size() - 1, 4);
        for (const auto& [path, node] : tree) {
            if (path == "/") continue;
            put(bytes, node->dir ? 0 : 1, 1);
            put(bytes, path.size(), 2);
            put(bytes, node->data.size(), 8);
            bytes.insert(bytes.end(), path.begin(), path.end());
            bytes.insert(bytes.end(), node->data.begin(), node->data.end());
        }
        put(bytes, checksum(bytes.data(), bytes.size()), 8);
        Fd out(openat(root.n, format.pending.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (out.n < 0) return rc::kGenericFailure;
        bool good = true;
        size_t pos = 0;
        while (pos < bytes.size()) {
            const auto n = ::write(out.n, bytes.data() + pos, bytes.size() - pos);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { good = false; break; }
            pos += static_cast<size_t>(n);
        }
        if (good && fsync(out.n)) good = false;
        const int close_result = ::close(out.n);
        out.n = -1;
        if (close_result) good = false;
        if (!good || renameat(root.n, format.pending.c_str(), root.n, format.bundle.c_str())) {
            if (unlinkat(root.n, format.pending.c_str(), 0) || fsync(root.n)) poisoned = true;
            return rc::kGenericFailure;
        }
        // A directory fsync failure is an indeterminate commit, never success.
        if (fsync(root.n)) { poisoned = true; return rc::kGenericFailure; }
        return 0;
    }
    uint32_t create(const std::string& path, bool dir, int64_t size) {
        const auto capacity = format.capacity;
        if (path == "/" || tree.contains(path)) return rc::kPathAlreadyExists;
        if (size < 0 || uint64_t(size) > capacity || uint64_t(size) > capacity - used()) return rc::kOutOfRange;
        if (tree.size() - 1 >= format.max_entries) return rc::kOutOfRange;
        auto it = tree.find(parent(path));
        if (it == tree.end() || !it->second->dir) return rc::kPathNotFound;
        tree[path] = std::make_shared<Node>(Node{dir, std::vector<uint8_t>(size)});
        return 0;
    }
    uint32_t remove(const std::string& path, bool dir, bool recursive, bool clean = false) {
        auto it = tree.find(path);
        if (it == tree.end() || it->second->dir != dir) return rc::kPathNotFound;
        if (path == "/" && !clean) return rc::kInvalidArgument;
        for (const auto& [p, n] : tree) {
            if (child(p, path)) {
                if (!recursive) return rc::kDirectoryNotEmpty;
                if (n.use_count() > 1) return rc::kTargetLocked;
            }
        }
        if (!clean && it->second.use_count() > 1) return rc::kTargetLocked;
        for (auto entry = tree.begin(); entry != tree.end();) {
            if (child(entry->first, path) || (!clean && entry->first == path)) entry = tree.erase(entry);
            else ++entry;
        }
        return 0;
    }
    uint32_t rename(const std::string& from, const std::string& to, bool dir) {
        auto it = tree.find(from);
        if (it == tree.end() || it->second->dir != dir) return rc::kPathNotFound;
        if (from == "/" || to == "/" || child(to, from)) return rc::kInvalidArgument;
        if (tree.contains(to)) return rc::kPathAlreadyExists;
        if (!tree.contains(parent(to)) || !tree.at(parent(to))->dir) return rc::kPathNotFound;
        auto next = tree;
        for (const auto& [p, n] : tree) {
            if (p != from && !child(p, from)) continue;
            const auto destination = to + p.substr(from.size());
            if (!valid_path(destination)) return rc::kTooLongPath;
            next.erase(p);
            next.emplace(destination, n);
        }
        tree.swap(next);
        return 0;
    }
};
class File final : public fs::VFile {
    std::shared_ptr<Store> store;
    std::shared_ptr<Node> node;
    uint32_t mode;
    uint64_t capacity;
public:
    File(std::shared_ptr<Store> s, std::shared_ptr<Node> n, uint32_t m)
        : store(std::move(s)), node(std::move(n)), mode(m), capacity(store->format.capacity) {}
    uint32_t read(int64_t offset, void* dst, uint64_t size, uint64_t* got) override {
        std::lock_guard guard(store->mu);
        *got = 0;
        if (!(mode & fs::kModeRead)) return rc::kReadNotPermitted;
        if (offset < 0 || uint64_t(offset) > capacity || size > capacity) return rc::kOutOfRange;
        const auto off = static_cast<uint64_t>(offset);
        *got = off >= node->data.size() ? 0 : std::min<uint64_t>(size, node->data.size() - off);
        if (*got) std::memcpy(dst, node->data.data() + off, *got);
        return 0;
    }
    uint32_t write(int64_t offset, const void* src, uint64_t size) override {
        std::lock_guard guard(store->mu);
        if (!(mode & fs::kModeWrite)) return rc::kWriteNotPermitted;
        if (offset < 0 || uint64_t(offset) > capacity || size > capacity - uint64_t(offset)) return rc::kOutOfRange;
        const auto end = uint64_t(offset) + size;
        if (end > node->data.size()) {
            if (!(mode & fs::kModeAppend)) return rc::kNoAppend;
            if (!size) return 0;
            if (end - node->data.size() > capacity - store->used()) return rc::kOutOfRange;
            node->data.resize(end);
        }
        if (size) std::memcpy(node->data.data() + offset, src, size);
        return 0;
    }
    uint32_t flush() override { return 0; } // Staged memory only; IFileSystem::Commit is the durability boundary.
    uint32_t set_size(int64_t size) override {
        std::lock_guard guard(store->mu);
        if (!(mode & fs::kModeWrite)) return rc::kWriteNotPermitted;
        if (size < 0 || uint64_t(size) > capacity) return rc::kOutOfRange;
        if (uint64_t(size) > node->data.size() && uint64_t(size) - node->data.size() > capacity - store->used())
            return rc::kOutOfRange;
        node->data.resize(size);
        return 0;
    }
    uint32_t get_size(int64_t* size) override {
        std::lock_guard guard(store->mu);
        *size = node->data.size();
        return 0;
    }
};
bool path_arg(Request& req, size_t index, std::string& path) {
    const auto b = req.in_buf(index);
    if (!b.addr || !b.size) return false;
    std::array<char, max_path + 1> bytes;
    const auto count = std::min<uint64_t>(b.size, bytes.size());
    if (!mem::copy_from_guest(b.addr, bytes.data(), count)) {
        NXLOG_W("fs.synthetic", "path input is not owned readable guest memory");
        return false;
    }
    const auto* p = bytes.data();
    const auto* end = static_cast<const char*>(std::memchr(p, 0, count));
    if (!end) return false;
    path.assign(p, end);
    return valid_path(path);
}
std::shared_ptr<Service> file_service(std::shared_ptr<fs::VFile> file, uint64_t capacity) {
    return make_iface("nn::fssrv::sf::IFile", [file, capacity](Service& s) {
        s.add_cmd(0, "Read", [file, capacity](Request& req, Response& rsp) -> uint32_t {
            if (req.in_size < 24) return rc::kInvalidArgument;
            const auto b = req.out_buf(0);
            const auto size = req.arg<uint64_t>(16);
            if ((!b.addr && size) || b.size < size) return rc::kInvalidArgument;
            if (size > capacity) return rc::kOutOfRange;
            std::vector<uint8_t> bytes(size);
            uint64_t got = 0;
            const auto result = file->read(req.arg<int64_t>(8), bytes.data(), size, &got);
            if (result) return result;
            if (got && !mem::copy_to_guest(b.addr, bytes.data(), got)) {
                NXLOG_W("fs.synthetic", "file output is not owned writable guest memory");
                return rc::kInvalidArgument;
            }
            rsp.push(got);
            return 0;
        });
        s.add_cmd(1, "Write", [file, capacity](Request& req, Response&) -> uint32_t {
            if (req.in_size < 24 || (req.arg<uint32_t>(0) & ~1u)) return rc::kInvalidArgument;
            const auto b = req.in_buf(0);
            const auto size = req.arg<uint64_t>(16);
            if ((!b.addr && size) || b.size < size) return rc::kInvalidArgument;
            if (size > capacity) return rc::kOutOfRange;
            std::vector<uint8_t> bytes(size);
            if (size && !mem::copy_from_guest(b.addr, bytes.data(), size)) {
                NXLOG_W("fs.synthetic", "file input is not owned readable guest memory");
                return rc::kInvalidArgument;
            }
            const auto result = file->write(req.arg<int64_t>(8), bytes.data(), size);
            return result ? result : ((req.arg<uint32_t>(0) & 1) ? file->flush() : 0);
        });
        s.add_cmd(2, "Flush", [file](Request&, Response&) { return file->flush(); });
        s.add_cmd(3, "SetSize", [file](Request& req, Response&) {
            return req.in_size < 8 ? rc::kInvalidArgument : file->set_size(req.arg<int64_t>(0));
        });
        s.add_cmd(4, "GetSize", [file](Request&, Response& rsp) {
            int64_t size = 0;
            const auto result = file->get_size(&size);
            if (!result) rsp.push(size);
            return result;
        });
    });
}
std::shared_ptr<Service> directory_service(std::vector<fs::DirItem> items) {
    auto list = std::make_shared<std::vector<fs::DirItem>>(std::move(items));
    auto pos = std::make_shared<size_t>(0);
    auto mu = std::make_shared<std::mutex>();
    return make_iface("nn::fssrv::sf::IDirectory", [list, pos, mu](Service& s) {
        s.add_cmd(0, "Read", [list, pos, mu](Request& req, Response& rsp) -> uint32_t {
            std::lock_guard guard(*mu);
            const auto b = req.out_buf(0);
            if (!b.addr && b.size) return rc::kInvalidArgument;
            const size_t n = std::min<uint64_t>(b.size / 0x310, list->size() - *pos);
            std::vector<uint8_t> bytes(n * 0x310);
            for (size_t i = 0; i < n; ++i) {
                auto* out = bytes.data() + i * 0x310;
                const auto& item = (*list)[*pos + i];
                std::memset(out, 0, 0x310);
                std::memcpy(out, item.name.data(), item.name.size());
                out[0x304] = item.is_dir ? 0 : 1;
                std::memcpy(out + 0x308, &item.size, 8);
            }
            if (n && !mem::copy_to_guest(b.addr, bytes.data(), bytes.size())) {
                NXLOG_W("fs.synthetic", "directory output is not owned writable guest memory");
                return rc::kInvalidArgument;
            }
            *pos += n;
            rsp.push<int64_t>(n);
            return 0;
        });
        s.add_cmd(1, "GetEntryCount", [list](Request&, Response& rsp) -> uint32_t {
            rsp.push<int64_t>(list->size());
            return 0;
        });
    });
}
std::shared_ptr<Service> filesystem_service(std::shared_ptr<Store> store) {
    return make_iface("nn::fssrv::sf::IFileSystem", [store](Service& s) {
        for (uint32_t command = 0; command <= 13; ++command) {
            s.add_cmd(command, "SyntheticSave", [store, command](Request& req, Response& rsp) -> uint32_t {
                std::lock_guard guard(store->mu);
                const auto capacity = store->format.capacity;
                std::string p, to;
                if (command != 10 && !path_arg(req, 0, p)) return rc::kInvalidArgument;
                if ((command == 5 || command == 6) && !path_arg(req, 1, to)) return rc::kInvalidArgument;
                switch (command) {
                case 0:
                    if (req.in_size < 16 || req.arg<uint32_t>(0)) return rc::kInvalidArgument;
                    return store->create(p, false, req.arg<int64_t>(8));
                case 1: return store->remove(p, false, false);
                case 2: return store->create(p, true, 0);
                case 3: return store->remove(p, true, false);
                case 4: return store->remove(p, true, true);
                case 5: return store->rename(p, to, false);
                case 6: return store->rename(p, to, true);
                case 7:
                    if (!store->tree.contains(p)) return rc::kPathNotFound;
                    rsp.push<uint32_t>(store->tree.at(p)->dir ? 0 : 1);
                    return 0;
                case 8: {
                    if (req.in_size < 4) return rc::kInvalidArgument;
                    const auto mode = req.arg<uint32_t>(0);
                    if (!(mode & 3) || (mode & ~7u) || ((mode & 4) && !(mode & 2))) return rc::kInvalidArgument;
                    const auto it = store->tree.find(p);
                    if (it == store->tree.end() || it->second->dir) return rc::kPathNotFound;
                    rsp.push_object(file_service(std::make_shared<File>(store, it->second, mode), capacity));
                    return 0;
                }
                case 9: {
                    if (req.in_size < 4) return rc::kInvalidArgument;
                    const auto mode = req.arg<uint32_t>(0);
                    if (!(mode & 3) || (mode & ~3u)) return rc::kInvalidArgument;
                    if (!store->tree.contains(p) || !store->tree.at(p)->dir) return rc::kPathNotFound;
                    std::vector<fs::DirItem> items;
                    for (const auto& [path, node] : store->tree)
                        if (path != "/" && parent(path) == p && (mode & (node->dir ? 1 : 2)))
                            items.push_back({path.substr(path.rfind('/') + 1), node->dir, static_cast<int64_t>(node->data.size())});
                    rsp.push_object(directory_service(std::move(items)));
                    return 0;
                }
                case 10: return store->commit();
                case 11:
                case 12:
                    if (!store->tree.contains(p)) return rc::kPathNotFound;
                    rsp.push<int64_t>(command == 11 ? capacity - store->used() : capacity);
                    return 0;
                case 13: return store->remove(p, true, true, true);
                }
                return rc::kNotImplemented;
            });
        }
    });
}
constexpr uint64_t max_account_save = 256ull * 1024 * 1024;   // whole-bundle in-memory backend bound (port policy)
constexpr size_t max_account_entries = 4096;
constexpr const char* namespace_lock = "nxrt-save-v1.lock";
constexpr const char* namespace_meta = "nxrt-save-v1.meta";
constexpr const char* namespace_meta_pending = "nxrt-save-v1.meta.pending";
std::string uid_hex(uint64_t hi, uint64_t lo) {
    // Upstream save keys spell the Uid's 16 bytes in memory order (fs.cpp save_key: account/<hex>).
    uint8_t raw[16];
    std::memcpy(raw, &hi, 8);
    std::memcpy(raw + 8, &lo, 8);
    std::string text;
    char byte[3];
    for (const auto b : raw) {
        std::snprintf(byte, sizeof byte, "%02x", b);
        text += byte;
    }
    return text;
}
std::string meta_text(uint64_t program_id, uint64_t owner_id, const std::string& uid, uint64_t size, uint64_t journal) {
    char text[256];
    std::snprintf(text, sizeof text,
        "nxrt-save-namespace-v1\nprogram_id=%016llx\nowner_id=%016llx\nuid=%s\nsize=%llu\njournal=%llu\n",
        static_cast<unsigned long long>(program_id), static_cast<unsigned long long>(owner_id), uid.c_str(),
        static_cast<unsigned long long>(size), static_cast<unsigned long long>(journal));
    return text;
}
// Walks every component of an absolute normalized path without following symlinks; returns the parent directory of the last one.
int open_parent_directory(const std::string& path, std::string* name) {
    Fd current(open("/", O_PATH | O_DIRECTORY | O_CLOEXEC));
    if (current.n < 0) fail_errno("open root anchor");
    size_t start = 1;
    for (;;) {
        const auto end = path.find('/', start);
        if (end == std::string::npos) {
            *name = path.substr(start);
            const int parent_fd = openat(current.n, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (parent_fd < 0) fail_errno("open namespace parent");
            return parent_fd;
        }
        Fd next(openat(current.n, path.substr(start, end - start).c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (next.n < 0) fail_errno("open existing namespace parent without symlinks");
        struct stat st{};
        if (fstat(next.n, &st)) fail_errno("stat namespace parent component");
        if (!S_ISDIR(st.st_mode)) fail("non-directory namespace parent component");
        std::swap(current.n, next.n);
        start = end + 1;
    }
}
void write_durably(int root, const char* pending, const char* name, const std::string& bytes) {
    Fd out(openat(root, pending, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (out.n < 0) fail_errno("create pending namespace metadata");
    size_t pos = 0;
    while (pos < bytes.size()) {
        const auto n = ::write(out.n, bytes.data() + pos, bytes.size() - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fail_errno("write namespace metadata");
        pos += static_cast<size_t>(n);
    }
    if (fsync(out.n)) fail_errno("persist namespace metadata");
    const int closed = ::close(out.n);
    out.n = -1;
    if (closed) fail_errno("close namespace metadata");
    if (renameat(root, pending, root, name)) fail_errno("publish namespace metadata");
    if (fsync(root)) fail_errno("persist namespace root");
}
} // namespace

// One explicitly selected account save namespace: the root directory and its exclusive lock, held until the last reference drops.
class SaveNamespace {
public:
    Fd root, lock;
    uint64_t program_id = 0, owner_id = 0, uid_hi = 0, uid_lo = 0, size = 0, journal = 0;
    std::mutex mu;
    std::weak_ptr<void> live;   // the mounted store, shared by every open IFileSystem like upstream's live save volume
    Format format() const {
        const auto uid = uid_hex(uid_hi, uid_lo);
        return Format{size, max_account_entries,
            {'N','X','R','T','-','A','C','C','T','-','S','A','V','E','-',1}, "account save v1",
            "account-" + uid + ".bundle", "account-" + uid + ".pending", namespace_lock, namespace_meta};
    }
};

std::shared_ptr<SaveNamespace> open_save_namespace(const std::string& absolute_root, SaveNamespaceMode mode, std::string* error) {
    try {
        if (!valid_path(absolute_root) || absolute_root == "/") fail("explicit absolute normalized namespace root required");
        const auto& title = profile();
        if (!title.program_id) fail("a configured title is required");
        if (!title.user_uid_hi && !title.user_uid_lo) fail("a configured user is required");
        auto ns = std::make_shared<SaveNamespace>();
        ns->program_id = title.program_id;
        ns->owner_id = title.save_data_owner_id ? title.save_data_owner_id : title.program_id;
        ns->uid_hi = title.user_uid_hi;
        ns->uid_lo = title.user_uid_lo;
        ns->size = title.account_save_size;
        ns->journal = title.account_save_journal;
        std::string name;
        Fd parent(open_parent_directory(absolute_root, &name));
        if (mode == SaveNamespaceMode::CreateNew) {
            if (!ns->size || ns->size > max_account_save) fail("account save size outside the supported policy");
            if (mkdirat(parent.n, name.c_str(), 0700)) {
                if (errno == EEXIST) fail("namespace root is occupied; create-new requires a fresh root");
                fail_errno("create namespace root");
            }
            if (fsync(parent.n)) fail_errno("persist namespace root creation");
        }
        ns->root.n = openat(parent.n, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (ns->root.n < 0) fail_errno("open namespace root without symlinks");
        const auto format = ns->format();
        struct stat st{};
        if (mode == SaveNamespaceMode::CreateNew) {
            inspect_root(ns->root.n, format);
            ns->lock.n = openat(ns->root.n, namespace_lock, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (ns->lock.n < 0) fail_errno("create namespace lock");
            if (flock(ns->lock.n, LOCK_EX | LOCK_NB)) fail("namespace is in use");
            write_durably(ns->root.n, namespace_meta_pending, namespace_meta,
                meta_text(ns->program_id, ns->owner_id, uid_hex(ns->uid_hi, ns->uid_lo), ns->size, ns->journal));
            inspect_root(ns->root.n, format);
        } else {
            inspect_root(ns->root.n, format);
            ns->lock.n = openat(ns->root.n, namespace_lock, O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
            if (ns->lock.n < 0) fail_errno("open namespace lock");
            if (fstat(ns->lock.n, &st) || !private_stat(st, false) || st.st_size != 0) fail("unsafe namespace lock");
            if (flock(ns->lock.n, LOCK_EX | LOCK_NB)) fail("namespace is in use");
            inspect_root(ns->root.n, format);
            Fd in(openat(ns->root.n, namespace_meta, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
            if (in.n < 0) fail_errno("open namespace metadata");
            if (fstat(in.n, &st) || !private_stat(st, false) || st.st_size <= 0 || st.st_size > 512)
                fail("unsafe namespace metadata");
            std::string text(static_cast<size_t>(st.st_size), '\0');
            size_t pos = 0;
            while (pos < text.size()) {
                const auto n = ::read(in.n, text.data() + pos, text.size() - pos);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) fail("read namespace metadata");
                pos += static_cast<size_t>(n);
            }
            unsigned long long program_id = 0, owner_id = 0, size = 0, journal = 0;
            char uid[33] = {};
            if (std::sscanf(text.c_str(), "nxrt-save-namespace-v1 program_id=%16llx owner_id=%16llx uid=%32[0-9a-f] size=%20llu journal=%20llu",
                    &program_id, &owner_id, uid, &size, &journal) != 5
                || meta_text(program_id, owner_id, uid, size, journal) != text)
                fail("malformed namespace metadata");
            if (program_id != ns->program_id || owner_id != ns->owner_id || uid != uid_hex(ns->uid_hi, ns->uid_lo))
                fail("namespace belongs to another title or user");
            if (!size || size > max_account_save) fail("recorded account save size outside the supported policy");
            ns->size = size;
            ns->journal = journal;
            Store validate(ns->root.n, ns->format(), nullptr);
        }
        NXLOG_I("fs.save", "account save namespace %s (%llu bytes)",
                mode == SaveNamespaceMode::CreateNew ? "created" : "reopened", static_cast<unsigned long long>(ns->size));
        if (error) error->clear();
        return ns;
    } catch (const std::exception& e) {
        NXLOG_E("fs.save", "save namespace unavailable: %s", e.what());
        if (error) *error = e.what();
        return nullptr;
    }
}

uint32_t save_namespace_ensure(const std::shared_ptr<SaveNamespace>& ns, uint64_t uid_hi, uint64_t uid_lo) {
    if ((!uid_hi && !uid_lo) || uid_hi != ns->uid_hi || uid_lo != ns->uid_lo) {
        NXLOG_W("fs.save", "EnsureSaveData: only the configured user's account save is in this namespace");
        return rc::kInvalidArgument;
    }
    try {
        std::lock_guard guard(ns->mu);
        if (const auto live = std::static_pointer_cast<Store>(ns->live.lock())) {
            // Live uncommitted changes are valid; a failed or indeterminate publication or unsafe disk state is not success.
            std::lock_guard store_guard(live->mu);
            if (live->poisoned) fail("an earlier commit is indeterminate");
            live->inspect();
            struct stat st{};
            if (fstatat(live->root.n, live->format.bundle.c_str(), &st, AT_SYMLINK_NOFOLLOW) || !private_stat(st, false))
                fail("the committed account save is missing or unsafe");
            return 0;
        }
        Store store(ns->root.n, ns->format(), nullptr);
        if (store.existed) return 0;
        // Creation is a durable empty commit; a failure leaves no bundle, so mounting still refuses.
        const auto result = store.commit();
        if (!result) NXLOG_I("fs.save", "account save created");
        return result;
    } catch (const std::exception& e) {
        NXLOG_E("fs.save", "EnsureSaveData failed: %s", e.what());
        return rc::kGenericFailure;
    }
}

uint32_t save_namespace_mount(const std::shared_ptr<SaveNamespace>& ns, uint8_t space, const uint8_t* attr,
                              std::shared_ptr<ipc::Service>* out) {
    // SaveDataAttribute: program id, Uid, system save id, type, rank, index (upstream fs.cpp parse_attr).
    if (space == 2 || space == 4) return rc::kPortSdCardNoDevice;   // upstream: no SD card
    // Only the user-space account save is in the namespace; other spaces are not aliased to it (upstream's key ignores the space).
    if (space != 1) {
        NXLOG_W("fs.save", "OpenSaveDataFileSystem: save data space %u is unavailable", space);
        return rc::kNotImplemented;
    }
    uint64_t program_id = 0, uid_hi = 0, uid_lo = 0, system_id = 0;
    uint16_t index = 0;
    std::memcpy(&program_id, attr, 8);
    std::memcpy(&uid_hi, attr + 8, 8);
    std::memcpy(&uid_lo, attr + 16, 8);
    std::memcpy(&system_id, attr + 24, 8);
    std::memcpy(&index, attr + 34, 2);
    if (attr[32] != 1) {
        NXLOG_W("fs.save", "OpenSaveDataFileSystem: save data type %u is unavailable", attr[32]);
        return rc::kNotImplemented;
    }
    // The primary (rank 0), index 0 save with no system save id is the only one; upstream's key would alias the others to it.
    if ((program_id && program_id != ns->program_id) || uid_hi != ns->uid_hi || uid_lo != ns->uid_lo || system_id || attr[33] ||
        index) {
        NXLOG_I("fs.save", "OpenSaveDataFileSystem: no such save data");
        return rc::kTargetNotFound;
    }
    try {
        std::lock_guard guard(ns->mu);
        auto store = std::static_pointer_cast<Store>(ns->live.lock());
        if (!store) {
            store = std::make_shared<Store>(ns->root.n, ns->format(), ns);
            if (!store->existed) {
                NXLOG_I("fs.save", "OpenSaveDataFileSystem: account save not created yet (EnsureSaveData first)");
                return rc::kTargetNotFound;
            }
        }
        auto filesystem = filesystem_service(store);
        ns->live = store;
        *out = std::move(filesystem);
        return 0;
    } catch (const std::exception& e) {
        NXLOG_E("fs.save", "OpenSaveDataFileSystem failed: %s", e.what());
        return rc::kGenericFailure;
    }
}

bool register_synthetic_save_service(const std::string& directory, std::string* error) {
    try {
        if (ipc::has_service("fs-test")) fail("fs-test already registered");
        auto store = std::make_shared<Store>(directory);
        add("fs-test", [store] { return filesystem_service(store); });
        if (error) error->clear();
        return true;
    } catch (const std::exception& e) {
        NXLOG_E("fs.synthetic", "registration failed: %s", e.what());
        if (error) *error = e.what();
        return false;
    }
}
} // namespace nxrt::services
#endif
