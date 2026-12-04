// SPDX-License-Identifier: GPL-3.0-or-later
// Shader cache (src/gfx/nvn/nvn_shaders.{h,cpp}): SHA-1 vectors, the control section, the cache's failure path, and the
// full offline cache: every block of the corpus manifest is looked up through shader_cache() and checked against the
// manifest (size, hash, stage, constants) and against the harness's results.tsv record (reflected bindings).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <optional>
#include <thread>
#include <unistd.h>
#endif

#include "nvn_shaders.h"
#include "test_framework.h"
#include "project_root.h"
NXTEST_GROUP(gfx_nvn_shaders)

using namespace nxrt::nvn::be;
namespace fs = std::filesystem;

namespace {

const std::string kCorpusDirStr = nxtest::project_path("work/shader_cache/corpus_code");
const char* kCorpusDir = kCorpusDirStr.c_str();

bool read_file(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream s;
    s << f.rdbuf();
    out = s.str();
    return true;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    std::istringstream in(s);
    while (std::getline(in, cur, sep)) out.push_back(cur);
    if (!s.empty() && s.back() == sep) out.push_back("");
    return out;
}

std::vector<std::string> sorted_tokens(const std::string& s) {
    std::vector<std::string> t;
    for (auto& x : split(s, ' '))
        if (!x.empty()) t.push_back(x);
    std::sort(t.begin(), t.end());
    return t;
}

// The control section of a block as the corpus files hold it (0x880 bytes), zeroed except what is set.
void make_control(uint8_t* ctrl, uint32_t code_size, uint32_t const_offset, uint32_t const_size) {
    std::memset(ctrl, 0, 0x880);
    auto put = [&](size_t off, uint32_t v) { std::memcpy(ctrl + off, &v, 4); };
    put(0, kShaderControlMagic);
    put(0x6f8, 0x100);
    put(0x6fc, const_size);
    put(0x700, const_offset);
    put(0x704, code_size);
    put(0x708, 0x30);
    put(0x748, 8);
    put(0x74c, 4);
    put(0x750, 2);
}

#ifndef _WIN32
struct ShaderPackFixture {
    static constexpr unsigned count = 8;
    fs::path root, dir, pack, fresh;
    bool ready = false;
    bool owns_root = false;
    std::vector<std::pair<std::string, std::optional<std::string>>> environment;

    ShaderPackFixture() {
        static std::atomic<unsigned> next{0};
        root = fs::path("build") / ("nxrt_shader_pack_" + std::to_string(::getpid()) + "_" + std::to_string(next++));
        dir = root / "spirv";
        pack = root / "spirv.preload.pack";
        fresh = root / "spirv.preload.pack.new";
        std::error_code ec;
        fs::create_directories("build", ec);
        owns_root = fs::create_directory(root, ec);
        ready = owns_root && fs::create_directory(dir, ec);
        ready = ready && set_env("NXRT_NVN_SHADER_PACK", "1") &&
                set_env("NXRT_NVN_SHADER_ORDER", (root / "order.txt").string()) &&
                set_env("NXRT_NVN_SHADER_PRELOAD_THREADS", "2") &&
                set_env("NXRT_NVN_SHADER_OVERRIDE", "");
    }

    ~ShaderPackFixture() {
        for (auto it = environment.rbegin(); it != environment.rend(); ++it) {
            if (it->second) ::setenv(it->first.c_str(), it->second->c_str(), 1);
            else ::unsetenv(it->first.c_str());
        }
        std::error_code ec;
        if (owns_root) fs::remove_all(root, ec);
    }

    bool set_env(const char* key, const std::string& value) {
        const char* old = std::getenv(key);
        environment.emplace_back(key, old ? std::optional<std::string>(old) : std::nullopt);
        return ::setenv(key, value.c_str(), 1) == 0;
    }

    static std::string hash(unsigned i) {
        const std::string code = "asset-free shader pack " + std::to_string(i);
        return sha1_hex(code.data(), code.size()).substr(0, 16);
    }

    static std::vector<uint32_t> words(unsigned local_x) {
        return {0x07230203, 0x00010000, 0, 6, 0,
                0x00020011, 1,                          // OpCapability Shader
                0x0003000e, 0, 1,                       // OpMemoryModel Logical GLSL450
                0x0005000f, 5, 4, 0x6e69616d, 0,        // OpEntryPoint GLCompute %4 "main"
                0x00060010, 4, 17, local_x, 1, 1,        // OpExecutionMode LocalSize
                0x00020013, 1,                          // OpTypeVoid
                0x00030021, 2, 1,                       // OpTypeFunction
                0x00050036, 1, 4, 0, 2,                 // OpFunction
                0x000200f8, 5, 0x000100fd, 0x00010038};  // OpLabel, OpReturn, OpFunctionEnd
    }

    static bool write(const fs::path& path, const void* data, size_t size) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        out.close();
        return static_cast<bool>(out);
    }

    bool seed(unsigned base = 1) {
        std::string results = "hash\tresources\tversion\n", order;
        for (unsigned i = 0; i < count; ++i) {
            const auto spv = words(base + i);
            if (!write(dir / (hash(i) + ".spv"), spv.data(), spv.size() * sizeof(uint32_t))) return false;
            results += hash(i) + "\t\t" + std::to_string(base) + "\n";
            order += hash(i) + "\n";
        }
        return write(dir / "results.tsv", results.data(), results.size()) &&
               write(root / "order.txt", order.data(), order.size());
    }

    bool build_pack() {
        ShaderCache writer;
        if (!writer.open(dir.string())) return false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < deadline) {
            std::error_code ec;
            if (fs::is_regular_file(fresh, ec)) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

    bool remove_spv() const {
        for (unsigned i = 0; i < count; ++i) {
            std::error_code ec;
            if (!fs::remove(dir / (hash(i) + ".spv"), ec)) return false;
        }
        return true;
    }
};
#endif

}  // namespace

NXTEST(sha1_standard_vectors) {
    CHECK_EQ(sha1_hex("", 0), std::string("da39a3ee5e6b4b0d3255bfef95601890afd80709"));
    CHECK_EQ(sha1_hex("abc", 3), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
    const std::string two_block = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ(sha1_hex(two_block.data(), two_block.size()), std::string("84983e441c3bd26ebaae4aa1f95129e5e54670f1"));
    // One million 'a', fed in uneven pieces to exercise the buffering.
    Sha1 s;
    std::string a(1000000, 'a');
    size_t off = 0, step = 1;
    while (off < a.size()) {
        size_t n = std::min(step, a.size() - off);
        s.update(a.data() + off, n);
        off += n;
        step = step * 7 % 131 + 1;
    }
    uint8_t d[20];
    s.finish(d);
    char hex[41];
    for (int i = 0; i < 20; i++) std::snprintf(hex + 2 * i, 3, "%02x", d[i]);
    CHECK_EQ(std::string(hex), std::string("34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
}

// Numbers in a harness record that do not fit an int are refused (the parser used a 32-bit long and overflowed before its range check).
NXTEST(harness_numbers_out_of_range) {
    std::vector<HarnessResource> r;
    CHECK(parse_harness_resources("cb2147483647=s0b1", r));
    CHECK_EQ(r.size(), size_t(1));
    if (!r.empty()) CHECK_EQ(r[0].bank, 2147483647);
    CHECK(!parse_harness_resources("cb2147483648=s0b1", r));
    CHECK(!parse_harness_resources("cb4294967297=s0b1", r));      // wrapped to 1 with a 32-bit accumulator
    CHECK(!parse_harness_resources("cb99999999999=s0b1", r));
    CHECK(!parse_harness_resources("sb[c0+0x100000000]=s0b1", r));
}

NXTEST(shader_hash_is_sha1_prefix) {
    CHECK_EQ(shader_hash(reinterpret_cast<const uint8_t*>("abc"), 3), std::string("a9993e364706816a"));
}

NXTEST(read_control_fields) {
    uint8_t ctrl[0x880];
    make_control(ctrl, 0x1400, 0x1300, 0x18);
    ShaderControl c = read_control(ctrl);
    CHECK(c.valid);
    CHECK_EQ(c.code_size, 0x1400u);
    CHECK_EQ(c.const_offset, 0x1300u);
    CHECK_EQ(c.const_size, 0x18u);
    CHECK_EQ(c.program_start, 0x30u);
    CHECK_EQ(c.program_size, 0x100u);
    CHECK_EQ(c.local_size[0], 8u);
    CHECK_EQ(c.local_size[1], 4u);
    CHECK_EQ(c.local_size[2], 2u);
    std::memset(ctrl, 0, sizeof ctrl);
    CHECK(!read_control(ctrl).valid);
}

NXTEST(read_control_on_first_corpus_block) {
    std::string manifest, code, ctrl;
    if (!read_file(fs::path(kCorpusDir) / "manifest.tsv", manifest)) {
        nxtest::skip("corpus manifest missing");
        return;
    }
    auto lines = split(manifest, '\n');
    if (lines.size() < 2) {
        nxtest::skip("corpus manifest empty");
        return;
    }
    auto head = split(lines[0], '\t');
    auto row = split(lines[1], '\t');
    auto col = [&](const char* name) {
        for (size_t i = 0; i < head.size(); i++)
            if (head[i] == name) return row[i];
        return std::string();
    };
    if (!read_file(fs::path(kCorpusDir) / col("code_file"), code) ||
        !read_file(fs::path(kCorpusDir) / col("ctrl_file"), ctrl) || ctrl.size() < 0x880) {
        nxtest::skip("corpus files missing");
        return;
    }
    ShaderControl c = read_control(reinterpret_cast<const uint8_t*>(ctrl.data()));
    CHECK(c.valid);
    CHECK_EQ(uint64_t(c.code_size), uint64_t(code.size()));
    CHECK_EQ(uint64_t(c.const_offset), std::stoull(col("const_off"), nullptr, 16));
    CHECK_EQ(uint64_t(c.const_size), std::stoull(col("const_size"), nullptr, 16));
    CHECK_EQ(uint64_t(c.program_start), std::stoull(col("program_start"), nullptr, 16));
}

NXTEST(cache_missing_directory_fails_quietly) {
    ShaderCache c;
    CHECK(!c.open("D:/no/such/shader/cache"));
    CHECK(!c.is_open());
    uint8_t code[64] = {}, ctrl[0x880];
    make_control(ctrl, sizeof code, 0, 0);
    CHECK(c.find(code, ctrl) == nullptr);
    CHECK(c.find_by_hash("0123456789abcdef") == nullptr);
    CHECK_EQ(c.loaded(), size_t(0));
    CHECK_EQ(c.missing(), size_t(0));
}

NXTEST(cache_rejects_malformed_control) {
    ShaderCache c;
    uint8_t code[64] = {}, ctrl[0x880] = {};  // no magic
    CHECK(c.find(code, ctrl) == nullptr);
    CHECK(c.find(nullptr, ctrl) == nullptr);
}

#ifndef _WIN32
NXTEST(posix_pack_roundtrip_concurrent_reads) {
    ShaderPackFixture f;
    REQUIRE(f.ready);
    REQUIRE(f.seed());
    REQUIRE(f.build_pack());
    REQUIRE(f.remove_spv());
    REQUIRE(f.set_env("NXRT_NVN_SHADER_PRELOAD_THREADS", "0"));
    ShaderCache cache;
    REQUIRE(cache.open(f.dir.string()));
    CHECK(fs::exists(f.pack));
    CHECK(!fs::exists(f.fresh));

    std::atomic<bool> go{false};
    std::atomic<unsigned> failed{0};
    std::vector<std::thread> readers;
    for (unsigned i = 0; i < f.count; ++i) readers.emplace_back([&, i] {
        const auto expected = f.words(i + 1);
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        for (unsigned n = 0; n < 16; ++n) {
            const ShaderInfo* shader = cache.load_stub(f.hash(i));
            if (!shader || shader->spirv != expected) {
                failed.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            // Each reader owns a different hash; force another pack read, not an in-memory cache hit.
            cache.release_stub_spirv(shader);
        }
    });
    go.store(true, std::memory_order_release);
    for (auto& reader : readers) reader.join();
    CHECK_EQ(failed.load(), 0u);
}

NXTEST(posix_pack_truncation_preserves_loaded_shader_and_fallback) {
    ShaderPackFixture f;
    REQUIRE(f.ready);
    REQUIRE(f.seed());
    REQUIRE(f.build_pack());
    REQUIRE(f.remove_spv());
    REQUIRE(f.set_env("NXRT_NVN_SHADER_PRELOAD_THREADS", "0"));
    ShaderCache cache;
    REQUIRE(cache.open(f.dir.string()));
    const ShaderInfo* loaded = cache.load_stub(f.hash(f.count - 1));
    REQUIRE(loaded);
    std::error_code ec;
    fs::resize_file(f.pack, 33, ec);  // Keep the header and only one byte of the first compressed frame.
    REQUIRE(!ec);
    CHECK(cache.load_stub(f.hash(0)) == nullptr);
    CHECK(cache.load_stub(f.hash(f.count - 1)) == loaded);
    CHECK(loaded->spirv == f.words(f.count));

    const auto fallback = f.words(19);
    REQUIRE(f.write(f.dir / (f.hash(2) + ".spv"), fallback.data(), fallback.size() * sizeof(uint32_t)));
    const ShaderInfo* shader = cache.load_stub(f.hash(2));
    REQUIRE(shader);
    CHECK(shader->spirv == fallback);
    ShaderCache reopened;
    REQUIRE(reopened.open(f.dir.string()));
    CHECK(reopened.load_stub(f.hash(0)) == nullptr);
    shader = reopened.load_stub(f.hash(2));
    REQUIRE(shader);
    CHECK(shader->spirv == fallback);
}

NXTEST(posix_pack_atomic_replacement_keeps_old_reader) {
    ShaderPackFixture f;
    REQUIRE(f.ready);
    REQUIRE(f.seed());
    REQUIRE(f.build_pack());
    REQUIRE(f.set_env("NXRT_NVN_SHADER_PRELOAD_THREADS", "0"));
    ShaderCache old;
    REQUIRE(old.open(f.dir.string()));
    // A changed results.tsv line invalidates the old frames for the builder, but not the open reader's snapshot.
    REQUIRE(f.seed(33));
    REQUIRE(f.set_env("NXRT_NVN_SHADER_PRELOAD_THREADS", "2"));
    REQUIRE(f.build_pack());
    REQUIRE(f.remove_spv());
    REQUIRE(f.set_env("NXRT_NVN_SHADER_PRELOAD_THREADS", "0"));
    ShaderCache replacement;
    REQUIRE(replacement.open(f.dir.string()));
    CHECK(!fs::exists(f.fresh));
    const ShaderInfo* before = old.load_stub(f.hash(0));
    const ShaderInfo* after = replacement.load_stub(f.hash(0));
    REQUIRE(before);
    REQUIRE(after);
    CHECK(before->spirv == f.words(1));
    CHECK(after->spirv == f.words(33));
}
#endif

NXTEST(corpus_all_blocks_through_shader_cache) {
    std::string manifest;
    if (!read_file(fs::path(kCorpusDir) / "manifest.tsv", manifest)) {
        nxtest::skip("corpus manifest missing");
        return;
    }
    if (!shader_cache().is_open()) {
        nxtest::skip("shader cache not open (no results.tsv in the configured or default folder)");
        return;
    }
    const fs::path dir(kCorpusDir);
    const std::string cache_dir = shader_cache().dir();
    std::string tsv;
    if (!read_file(fs::path(cache_dir) / "results.tsv", tsv)) {
        nxtest::skip("results.tsv unreadable");
        return;
    }
    std::unordered_map<std::string, std::string> resources;
    parse_results_tsv(tsv, resources);

    std::vector<std::string> head, failures, unknown;
    size_t rows = 0, found = 0, mismatches = 0, bindings = 0, with_storage = 0;
    std::map<std::string, size_t> stages, sources;
    auto fail_row = [&](const std::string& id, const std::string& why) {
        if (mismatches++ < 10) failures.push_back(id + ": " + why);
    };
    for (const std::string& raw : split(manifest, '\n')) {
        std::string line = raw;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto cells = split(line, '\t');
        if (cells.size() < 13) continue;
        if (head.empty()) {
            head = cells;
            continue;
        }
        auto col = [&](const char* name) {
            for (size_t i = 0; i < head.size(); i++)
                if (head[i] == name) return cells[i];
            return std::string();
        };
        rows++;
        const std::string id = col("id"), hash = col("code_sha1_16"), stage = col("stage");
        std::string code, ctrl;
        if (!read_file(dir / col("code_file"), code) || !read_file(dir / col("ctrl_file"), ctrl) || ctrl.size() < 0x880) {
            fail_row(id, "code or control file missing");
            continue;
        }
        const auto* cb = reinterpret_cast<const uint8_t*>(code.data());
        const auto* cc = reinterpret_cast<const uint8_t*>(ctrl.data());
        ShaderControl sc = read_control(cc);
        if (!sc.valid) {
            fail_row(id, "control magic");
            continue;
        }
        if (sc.code_size != code.size() || sc.code_size != std::stoul(col("code_size"), nullptr, 16)) {
            fail_row(id, "code size at control +0x704 differs from the file");
            continue;
        }
        if (shader_hash(cb, sc.code_size) != hash) {
            fail_row(id, "shader_hash(code) differs from code_sha1_16");
            continue;
        }
        const ShaderInfo* info = shader_cache().find(cb, cc);
        if (!info) {
            fail_row(id, "not found in the cache");
            continue;
        }
        found++;
        if (found == 1) {  // the same block again returns the same ShaderInfo, and find_by_hash sees it
            CHECK(shader_cache().find(cb, cc) == info);
            CHECK(shader_cache().find_by_hash(hash) == info);
        }
        if (info->hash != hash) fail_row(id, "ShaderInfo.hash differs");
        if (stage_name(info->stage) != stage) fail_row(id, "stage " + std::string(stage_name(info->stage)) + " vs " + stage);
        if (info->constants.size() != std::stoul(col("const_size"), nullptr, 16) ||
            info->constants.size() != sc.const_size)
            fail_row(id, "constant data length differs from const_size");
        auto rec = resources.find(hash);
        if (rec == resources.end()) {
            fail_row(id, "no results.tsv record");
        } else {
            std::string mine = describe_like_harness(info->refl);
            if (sorted_tokens(mine) != sorted_tokens(rec->second))
                fail_row(id, "reflected \"" + mine + "\" vs harness \"" + rec->second + "\"");
        }
        stages[stage_name(info->stage)]++;
        bool storage = false;
        for (const auto& b : info->refl.bindings) {
            bindings++;
            sources[source_name(b.nvn.source)]++;
            if (b.nvn.source == NvnSource::Unknown) {
                unknown.push_back(id + " set" + std::to_string(b.set) + " binding" + std::to_string(b.binding) + " " +
                                  b.name);
                fail_row(id, "binding " + b.name + " has no NVN meaning");
            }
            if (b.type == DescriptorType::StorageBuffer) storage = true;
        }
        if (storage) with_storage++;
    }

    std::printf("corpus: %zu blocks checked, %zu found in %s, %zu mismatches, %zu bindings, %zu blocks with storage "
                "buffers\n",
                rows, found, cache_dir.c_str(), mismatches, bindings, with_storage);
    for (auto& [k, v] : stages) std::printf("  stage %-9s %zu\n", k.c_str(), v);
    for (auto& [k, v] : sources) std::printf("  binding %-28s %zu\n", k.c_str(), v);
    for (auto& u : unknown) std::printf("  UNKNOWN meaning: %s\n", u.c_str());
    for (auto& f : failures) std::printf("  FAIL %s\n", f.c_str());
    std::printf("  loaded %zu, missing %zu\n", shader_cache().loaded(), shader_cache().missing());
    CHECK(rows > 0);
    CHECK_EQ(found, rows);
    CHECK_EQ(mismatches, size_t(0));
}
