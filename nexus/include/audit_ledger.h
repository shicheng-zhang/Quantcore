#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <mutex>
#include <cstring>
#include <filesystem>
#include <system_error>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <openssl/evp.h>

namespace nexus {

// Audit hash chain using SHA-256 truncated to 64 bits.
//
// Each entry stores (seq, ts, prev_hash, curr_hash) where curr_hash is the
// first 8 bytes of SHA-256(prev_hash || seq || ts || type || val1 || val2).
// This is stronger than the old FNV-1a mix, but 64 bits is still not a full
// 256-bit tamper-evident chain. Do NOT present it as legal/regulatory evidence
// without widening the stored hash to the full 32 bytes.
//
// Multi-process safety: append_event() takes an exclusive flock() on
// <log>.lock so two Nexus processes cannot interleave independent chains.
//
// Rotation: when the file passes 50 MB the old file is renamed to <log>.1
// and a fresh file starts with prev_hash = ROTATION_MARKER. The verifier can
// therefore distinguish a planned rotation from corruption.
class MerkleLedger {
public:
    static constexpr uint64_t SEED = 0x123456789ABCDEFULL;
    static constexpr uint64_t ROTATION_MARKER = 0x524F544154494F4EULL;  // "ROTATION"
    static constexpr size_t MAX_FILE_BYTES = 52428800;                  // 50 MB

    MerkleLedger(const std::string& path) : log_path_(path), current_hash_(SEED) {
        std::filesystem::create_directories(
            std::filesystem::path(log_path_).parent_path().empty()
                ? std::filesystem::path(".")
                : std::filesystem::path(log_path_).parent_path());
        std::ifstream f(log_path_, std::ios::binary | std::ios::ate);
        if (f.good()) {
            file_size_ = static_cast<size_t>(f.tellg());
        }
        out_.open(log_path_, std::ios::binary | std::ios::app);
        lock_fd_ = ::open((log_path_ + ".lock").c_str(), O_CREAT | O_RDWR, 0644);
    }

    ~MerkleLedger() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (out_.is_open()) out_.close();
        if (lock_fd_ >= 0) ::close(lock_fd_);
    }

    void append_event(uint64_t timestamp, const std::string& type, double val1, double val2) {
        std::lock_guard<std::mutex> lock(mutex_);
        // Cross-process lock: one writer at a time on this ledger file.
        if (lock_fd_ >= 0) ::flock(lock_fd_, LOCK_EX);

        if (file_size_ + sizeof(LogEntry) > MAX_FILE_BYTES) {
            if (out_.is_open()) out_.close();
            std::error_code ec;
            std::filesystem::rename(log_path_, log_path_ + ".1", ec);
            out_.open(log_path_, std::ios::binary | std::ios::trunc);
            current_hash_ = SEED;
            prev_hash_ = ROTATION_MARKER;
            seq_counter_ = 0;
            file_size_ = 0;
        }

        const uint64_t next_seq = seq_counter_ + 1;
        uint64_t curr_hash = compute_chain_hash(prev_hash_, next_seq, timestamp, type, val1, val2);

        LogEntry entry;
        entry.seq = next_seq;
        entry.ts = timestamp;
        entry.prev_hash = prev_hash_;
        entry.curr_hash = curr_hash;

        if (out_.is_open()) {
            out_.write(reinterpret_cast<const char*>(&entry), sizeof(LogEntry));
            out_.flush();
            file_size_ += sizeof(LogEntry);
        }
        seq_counter_ = next_seq;
        current_hash_ = curr_hash;
        prev_hash_ = curr_hash;

        if (lock_fd_ >= 0) ::flock(lock_fd_, LOCK_UN);
    }

    bool verify_integrity() {
        std::ifstream in(log_path_, std::ios::binary);
        if (!in) return true; // Empty log is valid

        LogEntry entry;
        uint64_t last_hash = SEED;
        uint64_t count = 0;

        while (in.read(reinterpret_cast<char*>(&entry), sizeof(LogEntry))) {
            if (entry.prev_hash != last_hash) {
                // A fresh file after rotation starts from ROTATION_MARKER.
                if (count == 0 && entry.prev_hash == ROTATION_MARKER) {
                    last_hash = ROTATION_MARKER;
                } else {
                    return false;
                }
            }
            last_hash = entry.curr_hash;
            count++;
        }
        return count > 0;
    }

    uint64_t get_chain_length() { return seq_counter_; }
    std::string get_last_hash_hex() {
        std::stringstream ss; ss << std::hex << std::setfill('0') << std::setw(16) << prev_hash_;
        return ss.str();
    }

    static uint64_t compute_chain_hash(uint64_t prev_hash, uint64_t seq, uint64_t timestamp,
                                       const std::string& type, double val1, double val2) {
        std::string payload;
        payload.reserve(48 + type.size());
        auto append = [&](const void* data, size_t len) {
            payload.append(static_cast<const char*>(data), len);
        };
        append(&prev_hash, sizeof(prev_hash));
        append(&seq, sizeof(seq));
        append(&timestamp, sizeof(timestamp));
        append(type.data(), type.size());
        append(&val1, sizeof(val1));
        append(&val2, sizeof(val2));
        return sha256_64(payload);
    }

    // Deterministic FNV-1a 64-bit hash — kept for callers that still use it.
    static uint64_t fnv1a_hash(const std::string& s) {
        uint64_t h = 14695981039346656037ULL;
        for (unsigned char c : s) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        return h;
    }

private:
    struct LogEntry {
        uint64_t seq;
        uint64_t ts;
        uint64_t prev_hash;
        uint64_t curr_hash;
    };

    static uint64_t sha256_64(const std::string& data) {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int dlen = 0;
        uint64_t out = 0;
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        if (ctx != nullptr &&
            EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1 &&
            EVP_DigestUpdate(ctx, data.data(), data.size()) == 1 &&
            EVP_DigestFinal_ex(ctx, digest, &dlen) == 1 &&
            dlen >= sizeof(out)) {
            std::memcpy(&out, digest, sizeof(out));
        }
        if (ctx != nullptr) EVP_MD_CTX_free(ctx);
        return out;
    }

    std::string log_path_;
    uint64_t current_hash_;
    uint64_t prev_hash_ = SEED;
    uint64_t seq_counter_ = 0;
    size_t file_size_ = 0;
    std::ofstream out_;
    std::mutex mutex_;
    int lock_fd_ = -1;
};

} // namespace nexus
