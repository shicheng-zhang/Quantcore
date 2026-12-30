/* Tests for the C audit ledger: append, restart resume, rotation, and the
 * file verifier (same cases as tests/test_ledger_verify.py). */
#include "nexus/audit_ledger.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(cond)) {                                                             \
            fprintf(stderr, "FAILED: %s\n  at %s:%d\n", #cond, __FILE__, __LINE__); \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                      \
    do {                                                                           \
        ++g_checks;                                                                \
        const double _a = (double)(a);                                             \
        const double _b = (double)(b);                                             \
        if (!(fabs(_a - _b) <= (tol))) {                                           \
            fprintf(stderr, "FAILED: |%.12g - %.12g| > %g\n  at %s:%d\n", _a, _b,  \
                    (double)(tol), __FILE__, __LINE__);                            \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

static void rm_ledger_files(const char *path) {
    char buffer[512];
    unlink(path);
    snprintf(buffer, sizeof(buffer), "%s.1", path);
    unlink(buffer);
    snprintf(buffer, sizeof(buffer), "%s.lock", path);
    unlink(buffer);
}

static void write_entry(FILE *f, uint64_t seq, uint64_t ts, uint64_t prev, uint64_t curr) {
    nexus_ledger_entry_t e;
    e.seq = seq;
    e.ts = ts;
    e.prev_hash = prev;
    e.curr_hash = curr;
    fwrite(&e, sizeof(e), 1, f);
}

static void test_hash_vector(void) {
    const uint64_t h = nexus_ledger_compute_chain_hash(NEXUS_LEDGER_SEED, 1, 1000,
                                                        "SYNTHETIC_TICK", 1.5, 0.02);
    CHECK(h == 0xffabb3f4b9db64e3ULL);
}

static void test_append_verify_and_restart_resume(void) {
    const char *path = "build/test_ledger_a.bin";
    rm_ledger_files(path);

    nexus_ledger_t ledger;
    CHECK(nexus_ledger_init(&ledger, path) == 0);
    CHECK(nexus_ledger_append(&ledger, 1000, "SYNTHETIC_TICK", 1.5, 0.02) == 0);
    for (uint64_t i = 1; i < 5; ++i) {
        CHECK(nexus_ledger_append(&ledger, 1000 + i, "SYNTHETIC_TICK", 100.0 + (double)i, 0.02) == 0);
    }
    CHECK(nexus_ledger_chain_length(&ledger) == 5);
    CHECK(nexus_ledger_verify_integrity(&ledger));

    char hex[17];
    nexus_ledger_last_hash_hex(&ledger, hex);
    CHECK(strlen(hex) == 16);

    /* First entry must match the documented hash vector and seed linkage. */
    {
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        if (f != NULL) {
            nexus_ledger_entry_t first;
            CHECK(fread(&first, sizeof(first), 1, f) == 1);
            CHECK(first.seq == 1);
            CHECK(first.prev_hash == NEXUS_LEDGER_SEED);
            CHECK(first.curr_hash == 0xffabb3f4b9db64e3ULL);
            fclose(f);
        }
    }

    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(path, &rep);
    CHECK(rep.valid);
    CHECK(rep.entries == 5);
    CHECK(rep.chain_breaks == 0);
    CHECK(rep.restarts == 0);
    CHECK(rep.rotations == 0);
    CHECK(rep.anomalies == 0);
    CHECK(rep.trailing_bytes == 0);
    CHECK(rep.has_head);
    CHECK(rep.has_first_seq);
    CHECK(rep.first_seq == 1);
    CHECK(rep.has_last_seq);
    CHECK(rep.last_seq == 5);
    {
        char head_hex[17];
        snprintf(head_hex, sizeof(head_hex), "%016llx", (unsigned long long)rep.head);
        CHECK(strcmp(head_hex, hex) == 0);
    }
    nexus_ledger_destroy(&ledger);

    /* Process restart: the new instance resumes seq and hash head. */
    CHECK(nexus_ledger_init(&ledger, path) == 0);
    CHECK(nexus_ledger_chain_length(&ledger) == 5);
    CHECK(nexus_ledger_append(&ledger, 2000, "SYNTHETIC_TICK", 1.0, 2.0) == 0);
    CHECK(nexus_ledger_chain_length(&ledger) == 6);
    CHECK(nexus_ledger_verify_integrity(&ledger));
    nexus_ledger_verify_file(path, &rep);
    CHECK(rep.valid);
    CHECK(rep.entries == 6);
    CHECK(rep.chain_breaks == 0);
    CHECK(rep.restarts == 0);
    CHECK(rep.last_seq == 6);
    nexus_ledger_destroy(&ledger);
    rm_ledger_files(path);
}

static void test_clean_restart_segments_verify(void) {
    const char *path = "build/test_ledger_b.bin";
    rm_ledger_files(path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f == NULL) return;
    uint64_t head = NEXUS_LEDGER_SEED;
    for (int i = 0; i < 3; ++i) {
        const uint64_t curr = 0xA000000000000000ULL + (uint64_t)i;
        write_entry(f, (uint64_t)i, 1000 + (uint64_t)i, head, curr);
        head = curr;
    }
    /* Second process segment re-roots from SEED (as the old engine did). */
    head = NEXUS_LEDGER_SEED;
    for (int i = 0; i < 2; ++i) {
        const uint64_t curr = 0xB000000000000000ULL + (uint64_t)i;
        write_entry(f, (uint64_t)i, 2000 + (uint64_t)i, head, curr);
        head = curr;
    }
    fclose(f);

    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(path, &rep);
    CHECK(rep.entries == 5);
    CHECK(rep.restarts == 1);
    CHECK(rep.chain_breaks == 0);
    CHECK(rep.valid);
    rm_ledger_files(path);
}

static void test_rotation_marker_segments_verify(void) {
    const char *path = "build/test_ledger_c.bin";
    rm_ledger_files(path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f == NULL) return;
    uint64_t head = NEXUS_LEDGER_SEED;
    for (int i = 1; i <= 3; ++i) {
        const uint64_t curr = 0x1111000000000000ULL + (uint64_t)i;
        write_entry(f, (uint64_t)i, 1000 + (uint64_t)i, head, curr);
        head = curr;
    }
    head = NEXUS_LEDGER_ROTATION_MARKER;
    for (int i = 1; i <= 2; ++i) {
        const uint64_t curr = 0x2222000000000000ULL + (uint64_t)i;
        write_entry(f, (uint64_t)i, 9000 + (uint64_t)i, head, curr);
        head = curr;
    }
    fclose(f);

    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(path, &rep);
    CHECK(rep.entries == 5);
    CHECK(rep.rotations == 1);
    CHECK(rep.chain_breaks == 0);
    CHECK(rep.valid);
    rm_ledger_files(path);
}

static void test_foreign_writer_detected(void) {
    const char *path = "build/test_ledger_d.bin";
    rm_ledger_files(path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f == NULL) return;
    uint64_t head = NEXUS_LEDGER_SEED;
    for (int i = 0; i < 3; ++i) {
        const uint64_t curr = 0xC000000000000000ULL + (uint64_t)i;
        write_entry(f, (uint64_t)i, 1000 + (uint64_t)i, head, curr);
        head = curr;
    }
    head = 0xDEADBEEFDEADBEEFULL;
    for (int i = 0; i < 2; ++i) {
        const uint64_t curr = 0xAAAA000000000000ULL + (uint64_t)i;
        write_entry(f, (uint64_t)i, 5000 + (uint64_t)i, head, curr);
        head = curr;
    }
    fclose(f);

    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(path, &rep);
    CHECK(rep.entries == 5);
    CHECK(rep.chain_breaks >= 1);
    CHECK(!rep.valid);
    CHECK(strstr(rep.diagnosis, "chain break") != NULL);
    rm_ledger_files(path);
}

static void test_tampered_entry_detected(void) {
    const char *path = "build/test_ledger_e.bin";
    rm_ledger_files(path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f == NULL) return;
    uint64_t head = NEXUS_LEDGER_SEED;
    for (int i = 0; i < 5; ++i) {
        const uint64_t curr = 0xB000000000000000ULL + (uint64_t)i;
        write_entry(f, (uint64_t)i, 1000 + (uint64_t)i, head, curr);
        head = curr;
    }
    fclose(f);

    /* Corrupt curr_hash of entry 2 (offset 2*32 + 24). */
    f = fopen(path, "r+b");
    CHECK(f != NULL);
    if (f == NULL) return;
    fseek(f, 2 * (long)NEXUS_LEDGER_ENTRY_SIZE + 24, SEEK_SET);
    const uint64_t bad = 0xBADBADBADULL;
    fwrite(&bad, sizeof(bad), 1, f);
    fclose(f);

    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(path, &rep);
    CHECK(!rep.valid);
    CHECK(rep.chain_breaks >= 1);
    rm_ledger_files(path);
}

static void test_truncated_tail_reported(void) {
    const char *path = "build/test_ledger_f.bin";
    rm_ledger_files(path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f == NULL) return;
    uint64_t head = NEXUS_LEDGER_SEED;
    for (int i = 0; i < 5; ++i) {
        const uint64_t curr = 0xD000000000000000ULL + (uint64_t)i;
        write_entry(f, (uint64_t)i, 1000 + (uint64_t)i, head, curr);
        head = curr;
    }
    fclose(f);

    CHECK(truncate(path, (off_t)(5 * NEXUS_LEDGER_ENTRY_SIZE - 7)) == 0);
    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(path, &rep);
    CHECK(rep.entries == 4);
    CHECK(rep.trailing_bytes == 25); /* 7 bytes missing from the 5th 32-byte entry */
    CHECK(rep.anomalies >= 1);
    CHECK(!rep.valid);
    rm_ledger_files(path);
}

static void test_empty_and_missing_files(void) {
    const char *path = "build/test_ledger_g.bin";
    rm_ledger_files(path);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f != NULL) fclose(f);

    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(path, &rep);
    CHECK(rep.entries == 0);
    CHECK(!rep.valid);
    CHECK(!rep.has_head);
    CHECK(strcmp(rep.diagnosis, "empty ledger") == 0);
    rm_ledger_files(path);

    nexus_ledger_verify_file("build/test_ledger_missing.bin", &rep);
    CHECK(rep.entries == 0);
    CHECK(!rep.valid);
}

static void test_rotation_trigger_with_small_cap(void) {
    const char *path = "build/test_ledger_h.bin";
    rm_ledger_files(path);
    nexus_ledger_t ledger;
    CHECK(nexus_ledger_init(&ledger, path) == 0);
    ledger.max_file_bytes = 64; /* 2 entries, then rotate */
    for (int i = 0; i < 3; ++i) {
        CHECK(nexus_ledger_append(&ledger, 1000 + (uint64_t)i, "SYNTHETIC_TICK", (double)i, 0.1) == 0);
    }
    CHECK(nexus_ledger_chain_length(&ledger) == 1);
    CHECK(nexus_ledger_verify_integrity(&ledger));

    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(path, &rep);
    CHECK(rep.entries == 1);
    CHECK(rep.rotations == 1);
    CHECK(rep.chain_breaks == 0);
    CHECK(rep.valid);
    CHECK(rep.last_seq == 1);

    char backup[512];
    snprintf(backup, sizeof(backup), "%s.1", path);
    nexus_ledger_verify_file(backup, &rep);
    CHECK(rep.entries == 2);
    CHECK(rep.valid);
    CHECK(rep.last_seq == 2);

    /* The new file starts from the rotation marker. */
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f != NULL) {
        nexus_ledger_entry_t first;
        CHECK(fread(&first, sizeof(first), 1, f) == 1);
        CHECK(first.prev_hash == NEXUS_LEDGER_ROTATION_MARKER);
        CHECK(first.seq == 1);
        fclose(f);
    }
    nexus_ledger_destroy(&ledger);
    rm_ledger_files(path);
}

int main(void) {
    test_hash_vector();
    test_append_verify_and_restart_resume();
    test_clean_restart_segments_verify();
    test_rotation_marker_segments_verify();
    test_foreign_writer_detected();
    test_tampered_entry_detected();
    test_truncated_tail_reported();
    test_empty_and_missing_files();
    test_rotation_trigger_with_small_cap();
    if (g_failures > 0) {
        fprintf(stderr, "%d of %d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("[OK] all C ledger tests passed (%d assertions)\n", g_checks);
    return 0;
}
