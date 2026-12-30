/* Audit hash chain (port of nexus/include/audit_ledger.h).
 *
 * Each 32-byte entry: seq, ts, prev_hash, curr_hash (native byte order).
 * curr_hash = first 8 bytes of SHA-256(prev || seq || ts || type || val1 || val2)
 * — a 64-bit truncated chain, useful for ordering, not full tamper evidence.
 *
 * Append is serialized with a pthread mutex and an exclusive flock() on
 * <path>.lock. At 50 MB the file rotates to <path>.1 and the new chain starts
 * from ROTATION_MARKER.
 *
 * Fix while porting: the C++ constructor always restarted from SEED and
 * seq 0, so appending to an existing file broke prev_hash linkage on every
 * restart. Here init() reads the last whole entry and resumes seq/head from it.
 */
#ifndef NEXUS_AUDIT_LEDGER_H
#define NEXUS_AUDIT_LEDGER_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_LEDGER_SEED 0x123456789ABCDEFULL
#define NEXUS_LEDGER_ROTATION_MARKER 0x524F544154494F4EULL /* "ROTATION" */
#define NEXUS_LEDGER_ENTRY_SIZE 32u
#define NEXUS_LEDGER_MAX_FILE_BYTES 52428800u /* 50 MB */

typedef struct {
    uint64_t seq;
    uint64_t ts;
    uint64_t prev_hash;
    uint64_t curr_hash;
} nexus_ledger_entry_t;

typedef struct {
    char *path;
    int fd;
    int lock_fd;
    pthread_mutex_t mutex;
    uint64_t current_hash;
    uint64_t prev_hash;
    uint64_t seq_counter;
    size_t file_size;
    size_t max_file_bytes; /* default NEXUS_LEDGER_MAX_FILE_BYTES; tests may lower it */
    bool open_ok;
} nexus_ledger_t;

/* Returns 0 on success, -1 on failure (bad path, open error). Repairs a
 * truncated trailing partial entry by truncating to the last whole entry. */
int nexus_ledger_init(nexus_ledger_t *ledger, const char *path);
void nexus_ledger_destroy(nexus_ledger_t *ledger);

/* Appends one chained entry. Returns 0 on success, -1 on I/O or lock error. */
int nexus_ledger_append(nexus_ledger_t *ledger, uint64_t timestamp_ns, const char *type,
                        double val1, double val2);

/* Strict internal linkage check of the current file (rotation marker allowed
 * at the first entry). Missing file returns true, as in the C++ original. */
bool nexus_ledger_verify_integrity(const nexus_ledger_t *ledger);

uint64_t nexus_ledger_chain_length(nexus_ledger_t *ledger);
void nexus_ledger_last_hash_hex(nexus_ledger_t *ledger, char out[17]);

uint64_t nexus_ledger_compute_chain_hash(uint64_t prev_hash, uint64_t seq, uint64_t timestamp,
                                         const char *type, double val1, double val2);

/* File audit equivalent to the Python web `_verify_ledger_file`: tolerates
 * clean restarts (prev_hash == SEED after the first entry) and planned rotation
 * markers, counts chain breaks and sequence gaps as anomalies, and reports a
 * truncated tail. Never raises; reports instead. */
typedef struct {
    bool valid;
    uint64_t entries;
    uint64_t chain_breaks;
    uint64_t restarts;
    uint64_t rotations;
    uint64_t anomalies;
    size_t trailing_bytes;
    size_t size_bytes;
    bool has_head;
    uint64_t head;
    bool has_first_seq;
    uint64_t first_seq;
    bool has_last_seq;
    uint64_t last_seq;
    char diagnosis[256];
} nexus_ledger_report_t;

void nexus_ledger_verify_file(const char *path, nexus_ledger_report_t *report);

#endif /* NEXUS_AUDIT_LEDGER_H */
