// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/hipc.h"
#include "data/hipc_vectors.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using nxrt::hipc::Message;
using nxrt_test::HipcVec;

Message expected_message(const HipcVec& v) {
    Message m;
    m.type = v.type;
    m.has_pid = v.has_pid;
    m.pid = v.pid;
    m.copy.assign(v.copy, v.copy + v.n_copy);
    m.move.assign(v.move, v.move + v.n_move);
    for (uint32_t i = 0; i < v.n_ptr; ++i)
        m.ptrs.push_back({v.ptr[i].addr, v.ptr[i].size, v.ptr[i].index});
    for (uint32_t i = 0; i < v.n_send; ++i)
        m.send.push_back({v.send[i].addr, v.send[i].size, v.send[i].attr});
    for (uint32_t i = 0; i < v.n_recv; ++i)
        m.recv.push_back({v.recv[i].addr, v.recv[i].size, v.recv[i].attr});
    for (uint32_t i = 0; i < v.n_exch; ++i)
        m.exch.push_back({v.exch[i].addr, v.exch[i].size, v.exch[i].attr});
    m.recv_list_flags = v.recv_list_flags;
    for (uint32_t i = 0; i < v.n_recv_list; ++i)
        m.recv_list.push_back({v.recv_list[i].addr, v.recv_list[i].size});
    if (v.payload_size) m.raw.assign(v.payload, v.payload + v.payload_size);
    return m;
}

bool same(const nxrt::hipc::PtrDesc& a, const nxrt::hipc::PtrDesc& b) {
    return a.addr == b.addr && a.size == b.size && a.index == b.index;
}
bool same(const nxrt::hipc::BufDesc& a, const nxrt::hipc::BufDesc& b) {
    return a.addr == b.addr && a.size == b.size && a.attr == b.attr;
}
bool same(const nxrt::hipc::RecvDesc& a, const nxrt::hipc::RecvDesc& b) {
    return a.addr == b.addr && a.size == b.size;
}
template <typename T>
bool same_list(const std::vector<T>& a, const std::vector<T>& b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](const T& x, const T& y) { return same(x, y); });
}

bool matches(const Message& m, const HipcVec& v) {
    const Message e = expected_message(v);
    return m.type == e.type && m.has_pid == e.has_pid && m.pid == e.pid &&
           m.copy == e.copy && m.move == e.move &&
           same_list(m.ptrs, e.ptrs) && same_list(m.send, e.send) &&
           same_list(m.recv, e.recv) && same_list(m.exch, e.exch) &&
           m.recv_list_flags == e.recv_list_flags && same_list(m.recv_list, e.recv_list) &&
           m.pad_before == v.raw_pad_before_bytes &&
           m.raw.size() == v.raw_size_words * 4u - v.raw_pad_before_bytes &&
           m.raw.size() >= v.payload_size &&
           (!v.payload_size || std::memcmp(m.raw.data(), v.payload, v.payload_size) == 0);
}

bool check_vector(const HipcVec& v) {
    std::string err;
    Message decoded;
    if (!nxrt::hipc::parse(v.words, v.n_words, decoded, &err) || !matches(decoded, v)) {
        std::fprintf(stderr, "FAIL %s: decode mismatch (%s)\n", v.name, err.c_str());
        return false;
    }
    const Message input = expected_message(v);
    std::vector<uint32_t> encoded(v.n_words);
    const size_t count = nxrt::hipc::build(input, encoded.data(), encoded.size(), &err);
    if (count != v.n_words || nxrt::hipc::built_size_words(input) != v.n_words ||
        !std::equal(encoded.begin(), encoded.end(), v.words)) {
        std::fprintf(stderr, "FAIL %s: encoded wire bytes differ (%s)\n", v.name, err.c_str());
        return false;
    }
    for (size_t n = 0; n < v.n_words; ++n) {
        if (nxrt::hipc::parse(v.words, n, decoded, &err) || err.empty()) {
            std::fprintf(stderr, "FAIL %s: truncation at %zu words was accepted\n", v.name, n);
            return false;
        }
    }
    if (nxrt::hipc::build(input, encoded.data(), encoded.size() - 1, &err) || err.empty()) {
        std::fprintf(stderr, "FAIL %s: undersized output was accepted\n", v.name);
        return false;
    }
    return true;
}
}  // namespace

int main() {
    static_assert(sizeof(void*) == 8, "The component proof requires a 64-bit host");
    for (size_t i = 0; i < nxrt_test::kHipcVectorCount; ++i)
        if (!check_vector(nxrt_test::kHipcVectors[i])) return 1;
    Message invalid;
    invalid.ptrs.push_back({1ull << 39, 1, 0});
    uint32_t words[16]{};
    std::string err;
    if (nxrt::hipc::build(invalid, words, 16, &err) || err.empty()) {
        std::fprintf(stderr, "FAIL: out-of-range guest descriptor address was accepted\n");
        return 1;
    }
    std::printf("PASS: %zu upstream HIPC vectors, exact wire encoding, truncation and bounds checks\n",
                nxrt_test::kHipcVectorCount);
    std::puts("Component proof only: no game startup, Android Activity, graphics, audio or gameplay.");
    return 0;
}
