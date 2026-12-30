#include "nexus/audit_ledger.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static int ensure_parent_dir(const char *path) {
    char buffer[4096];
    const size_t len = strlen(path);
    if (len == 0 || len >= sizeof(buffer)) return -1;
    memcpy(buffer, path, len + 1);
    char *slash = strrchr(buffer, '/');
    if (slash == NULL || slash == buffer) return 0;
    *slash = '\0';
    for (char *p = buffer + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buffer, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(buffer, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

uint64_t nexus_ledger_compute_chain_hash(uint64_t prev_hash, uint64_t seq, uint64_t timestamp,
                                         const char *type, double val1, double val2) {
    const size_t type_len = type != NULL ? strlen(type) : 0;
    const size_t payload_len = 8 + 8 + 8 + type_len + 8 + 8;
    unsigned char *payload = malloc(payload_len);
    if (payload == NULL) return 0;
    size_t off = 0;
    memcpy(payload + off, &prev_hash, 8);
    off += 8;
    memcpy(payload + off, &seq, 8);
    off += 8;
    memcpy(payload + off, &timestamp, 8);
    off += 8;
    if (type_len > 0) memcpy(payload + off, type, type_len);
    off += type_len;
    memcpy(payload + off, &val1, 8);
    off += 8;
    memcpy(payload + off, &val2, 8);

    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int dlen = 0;
    uint64_t out = 0;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (ctx != NULL && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1 &&
        EVP_DigestUpdate(ctx, payload, payload_len) == 1 &&
        EVP_DigestFinal_ex(ctx, digest, &dlen) == 1 && dlen >= sizeof(out)) {
        memcpy(&out, digest, sizeof(out));
    }
    if (ctx != NULL) EVP_MD_CTX_free(ctx);
    free(payload);
    return out;
}

int nexus_ledger_init(nexus_ledger_t *ledger, const char *path) {
    if (ledger == NULL || path == NULL) return -1;
    memset(ledger, 0, sizeof(*ledger));
    pthread_mutex_init(&ledger->mutex, NULL);
    ledger->fd = -1;
    ledger->lock_fd = -1;
    ledger->max_file_bytes = NEXUS_LEDGER_MAX_FILE_BYTES;
    ledger->prev_hash = NEXUS_LEDGER_SEED;
    ledger->current_hash = NEXUS_LEDGER_SEED;
    const size_t path_len = strlen(path) + 1;
    ledger->path = malloc(path_len);
    if (ledger->path == NULL) return -1;
    memcpy(ledger->path, path, path_len);
    ensure_parent_dir(path);

    ledger->fd = open(path, O_RDWR | O_CREAT, 0644);
    if (ledger->fd < 0) return -1;

    struct stat st;
    if (fstat(ledger->fd, &st) == 0) {
        size_t size = (size_t)st.st_size;
        const size_t body = size - (size % NEXUS_LEDGER_ENTRY_SIZE);
        if (body != size && ftruncate(ledger->fd, (off_t)body) == 0) size = body;
        ledger->file_size = size;
        if (size >= NEXUS_LEDGER_ENTRY_SIZE) {
            nexus_ledger_entry_t last;
            const ssize_t n = pread(ledger->fd, &last, sizeof(last),
                                    (off_t)(size - NEXUS_LEDGER_ENTRY_SIZE));
            if (n == (ssize_t)sizeof(last)) {
                /* Resume the chain from the existing head (restart fix). */
                ledger->seq_counter = last.seq;
                ledger->prev_hash = last.curr_hash;
                ledger->current_hash = last.curr_hash;
            }
        }
        ledger->open_ok = true;
    } else {
        return -1;
    }

    {
        const size_t lock_len = strlen(path) + sizeof(".lock");
        char *lock_path = malloc(lock_len);
        if (lock_path != NULL) {
            snprintf(lock_path, lock_len, "%s.lock", path);
            ledger->lock_fd = open(lock_path, O_CREAT | O_RDWR, 0644);
            free(lock_path);
        }
    }
    return 0;
}

void nexus_ledger_destroy(nexus_ledger_t *ledger) {
    if (ledger == NULL) return;
    pthread_mutex_lock(&ledger->mutex);
    if (ledger->fd >= 0) close(ledger->fd);
    if (ledger->lock_fd >= 0) close(ledger->lock_fd);
    ledger->fd = -1;
    ledger->lock_fd = -1;
    pthread_mutex_unlock(&ledger->mutex);
    pthread_mutex_destroy(&ledger->mutex);
    free(ledger->path);
    ledger->path = NULL;
}

int nexus_ledger_append(nexus_ledger_t *ledger, uint64_t timestamp_ns, const char *type,
                        double val1, double val2) {
    if (ledger == NULL || !ledger->open_ok || ledger->fd < 0) return -1;
    pthread_mutex_lock(&ledger->mutex);
    if (ledger->lock_fd >= 0) flock(ledger->lock_fd, LOCK_EX);

    int rc = 0;
    if (ledger->file_size + NEXUS_LEDGER_ENTRY_SIZE > ledger->max_file_bytes) {
        close(ledger->fd);
        const size_t backup_len = strlen(ledger->path) + 3;
        char *backup = malloc(backup_len);
        if (backup != NULL) {
            snprintf(backup, backup_len, "%s.1", ledger->path);
            rename(ledger->path, backup);
            free(backup);
        }
        ledger->fd = open(ledger->path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (ledger->fd < 0) {
            ledger->open_ok = false;
            rc = -1;
            goto unlock;
        }
        ledger->prev_hash = NEXUS_LEDGER_ROTATION_MARKER;
        ledger->current_hash = NEXUS_LEDGER_SEED;
        ledger->seq_counter = 0;
        ledger->file_size = 0;
    }

    {
        const uint64_t next_seq = ledger->seq_counter + 1;
        const uint64_t curr =
            nexus_ledger_compute_chain_hash(ledger->prev_hash, next_seq, timestamp_ns, type, val1, val2);
        nexus_ledger_entry_t entry;
        entry.seq = next_seq;
        entry.ts = timestamp_ns;
        entry.prev_hash = ledger->prev_hash;
        entry.curr_hash = curr;
        const ssize_t written = pwrite(ledger->fd, &entry, sizeof(entry), (off_t)ledger->file_size);
        if (written != (ssize_t)sizeof(entry)) {
            rc = -1;
        } else {
            ledger->file_size += sizeof(entry);
            ledger->seq_counter = next_seq;
            ledger->prev_hash = curr;
            ledger->current_hash = curr;
        }
    }

unlock:
    if (ledger->lock_fd >= 0) flock(ledger->lock_fd, LOCK_UN);
    pthread_mutex_unlock(&ledger->mutex);
    return rc;
}

bool nexus_ledger_verify_integrity(const nexus_ledger_t *ledger) {
    if (ledger == NULL || ledger->path == NULL) return false;
    FILE *f = fopen(ledger->path, "rb");
    if (f == NULL) return true; /* mirrors the C++ original for a missing file */

    uint64_t head = NEXUS_LEDGER_SEED;
    uint64_t count = 0;
    nexus_ledger_entry_t entry;
    while (fread(&entry, 1, sizeof(entry), f) == sizeof(entry)) {
        if (entry.prev_hash != head &&
            !(count == 0 && entry.prev_hash == NEXUS_LEDGER_ROTATION_MARKER)) {
            fclose(f);
            return false;
        }
        head = entry.curr_hash;
        ++count;
    }
    fclose(f);
    return count > 0;
}

uint64_t nexus_ledger_chain_length(nexus_ledger_t *ledger) {
    if (ledger == NULL) return 0;
    pthread_mutex_lock(&ledger->mutex);
    const uint64_t value = ledger->seq_counter;
    pthread_mutex_unlock(&ledger->mutex);
    return value;
}

void nexus_ledger_last_hash_hex(nexus_ledger_t *ledger, char out[17]) {
    uint64_t hash = 0;
    if (ledger != NULL) {
        pthread_mutex_lock(&ledger->mutex);
        hash = ledger->prev_hash;
        pthread_mutex_unlock(&ledger->mutex);
    }
    snprintf(out, 17, "%016llx", (unsigned long long)hash);
}

void nexus_ledger_verify_file(const char *path, nexus_ledger_report_t *report) {
    if (report == NULL) return;
    memset(report, 0, sizeof(*report));
    if (path == NULL) {
        snprintf(report->diagnosis, sizeof(report->diagnosis), "ledger unreadable");
        return;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        snprintf(report->diagnosis, sizeof(report->diagnosis), "ledger unreadable");
        return;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        snprintf(report->diagnosis, sizeof(report->diagnosis), "ledger unreadable");
        return;
    }
    const long total_long = ftell(f);
    if (total_long < 0) {
        fclose(f);
        snprintf(report->diagnosis, sizeof(report->diagnosis), "ledger unreadable");
        return;
    }
    const size_t size = (size_t)total_long;
    rewind(f);
    unsigned char *raw = malloc(size > 0 ? size : 1);
    if (raw == NULL) {
        fclose(f);
        snprintf(report->diagnosis, sizeof(report->diagnosis), "out of memory");
        return;
    }
    const size_t read_bytes = fread(raw, 1, size, f);
    fclose(f);

    const size_t body = read_bytes - (read_bytes % NEXUS_LEDGER_ENTRY_SIZE);
    const size_t trailing = read_bytes - body;
    report->size_bytes = size;
    report->trailing_bytes = trailing;

    uint64_t head = NEXUS_LEDGER_SEED;
    uint64_t prev_seq = 0;
    bool have_prev_seq = false;
    for (size_t offset = 0; offset < body; offset += NEXUS_LEDGER_ENTRY_SIZE) {
        nexus_ledger_entry_t entry;
        memcpy(&entry, raw + offset, sizeof(entry));

        if (entry.prev_hash != head) {
            if (entry.prev_hash == NEXUS_LEDGER_ROTATION_MARKER) {
                report->rotations++;
            } else if (entry.prev_hash == NEXUS_LEDGER_SEED && offset > 0) {
                report->restarts++;
            } else {
                report->chain_breaks++;
                report->anomalies++;
            }
        }
        if (have_prev_seq) {
            if (entry.seq == prev_seq + 1) {
                /* expected */
            } else if (report->restarts > 0 && entry.seq == 0) {
                /* sequence reset by a clean restart */
            } else if (report->rotations > 0 && entry.seq == 1) {
                /* sequence reset by a planned rotation */
            } else {
                report->anomalies++;
            }
        }
        if (!report->has_first_seq) {
            report->has_first_seq = true;
            report->first_seq = entry.seq;
        }
        report->has_last_seq = true;
        report->last_seq = entry.seq;
        prev_seq = entry.seq;
        have_prev_seq = true;
        head = entry.curr_hash;
        report->entries++;
    }
    if (trailing > 0) report->anomalies++;
    if (report->entries > 0) {
        report->has_head = true;
        report->head = head;
    }
    report->valid = report->entries > 0 && report->anomalies == 0;

    if (report->entries == 0) {
        snprintf(report->diagnosis, sizeof(report->diagnosis), "empty ledger");
    } else if (report->chain_breaks > 0) {
        snprintf(report->diagnosis, sizeof(report->diagnosis),
                 "%llu chain break(s): more than one writer process appended to this file.",
                 (unsigned long long)report->chain_breaks);
    } else if (report->restarts > 0 || report->rotations > 0) {
        snprintf(report->diagnosis, sizeof(report->diagnosis),
                 "%llu clean process restart(s) and %llu planned rotation(s); chain re-rooted as designed.",
                 (unsigned long long)report->restarts, (unsigned long long)report->rotations);
    } else {
        snprintf(report->diagnosis, sizeof(report->diagnosis), "chain intact");
    }
    free(raw);
}
