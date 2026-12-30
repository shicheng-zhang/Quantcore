#include "nexus/supervisor.h"
#include "quantcore/json.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static const char *const SERVICES[] = {"nexus", "hivemind", "surveillance"};

static int known_service(const char *service) {
    for (size_t i = 0; i < sizeof(SERVICES) / sizeof(SERVICES[0]); ++i) {
        if (strcmp(SERVICES[i], service) == 0) return 1;
    }
    return 0;
}

static const char *service_subcmd(const char *service) {
    if (strcmp(service, "nexus") == 0) return "engine";
    if (strcmp(service, "hivemind") == 0) return "hivemind";
    return "surveil";
}

static void mkdir_parents(const char *path) {
    if (path == NULL) return;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
    char *slash = strrchr(buf, '/');
    if (slash == NULL) return;
    *slash = '\0';
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') { *p = '\0'; mkdir(buf, 0755); *p = '/'; }
    }
    mkdir(buf, 0755);
}

static void pid_path(char *out, size_t cap, const char *data_dir, const char *service) {
    snprintf(out, cap, "%s/runtime/%s.pid", data_dir, service);
}

static int read_pid(const char *data_dir, const char *service) {
    char path[640];
    pid_path(path, sizeof(path), data_dir, service);
    FILE *f = fopen(path, "r");
    if (f == NULL) return -1;
    int pid = -1;
    if (fscanf(f, "%d", &pid) != 1) pid = -1;
    fclose(f);
    return pid;
}

void qc_supervisor_write_state(const char *data_dir) {
    if (data_dir == NULL) return;
    char path[640];
    snprintf(path, sizeof(path), "%s/runtime/supervisor.json", data_dir);
    mkdir_parents(path);
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{");
    int first = 1;
    for (size_t i = 0; i < sizeof(SERVICES) / sizeof(SERVICES[0]); ++i) {
        const int pid = read_pid(data_dir, SERVICES[i]);
        if (pid <= 0) continue;
        if (kill(pid, 0) != 0 && errno == ESRCH) continue;
        if (!first) qc_sb_append(&sb, ",");
        first = 0;
        qc_sb_append(&sb, "\"");
        qc_sb_append(&sb, SERVICES[i]);
        qc_sb_appendf(&sb, "\":{\"pid\":%d}", pid);
    }
    qc_sb_append(&sb, "}");
    char tmp[700];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (f != NULL) {
        fwrite(qc_sb_cstr(&sb), 1, strlen(qc_sb_cstr(&sb)), f);
        fclose(f);
        if (rename(tmp, path) != 0) remove(tmp);
    }
    qc_sb_free(&sb);
}

int qc_supervisor_status(const char *data_dir, const char *service, int *pid_out) {
    if (data_dir == NULL || service == NULL || !known_service(service)) return 0;
    const int pid = read_pid(data_dir, service);
    if (pid <= 0) return 0;
    if (kill(pid, 0) == 0 || errno == EPERM) {
        if (pid_out) *pid_out = pid;
        return 1;
    }
    return 0;
}

int qc_supervisor_start(const char *root, const char *data_dir, const char *service) {
    if (root == NULL || data_dir == NULL || service == NULL || !known_service(service)) return -1;
    if (qc_supervisor_status(data_dir, service, NULL)) return 0;

    char self[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n <= 0) return -1;
    self[n] = '\0';

    char log_path[640];
    snprintf(log_path, sizeof(log_path), "%s/runtime/%s.log", data_dir, service);
    mkdir_parents(log_path);
    char tmp_log[672];
    snprintf(tmp_log, sizeof(tmp_log), "%s.tmp", log_path);
    FILE *logf = fopen(tmp_log, "wb");
    if (logf == NULL) return -1;

    const pid_t pid = fork();
    if (pid < 0) {
        fclose(logf);
        remove(tmp_log);
        return -1;
    }
    if (pid == 0) {
        setsid();
        if (chdir(root) != 0) _exit(1);
        const int fd = fileno(logf);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        fclose(logf);
        /* Ensure the runtime directory exists relative to the new cwd. */
        execl(self, self, service_subcmd(service), (char *)NULL);
        _exit(127);
    }
    fclose(logf);
    if (rename(tmp_log, log_path) != 0) remove(tmp_log);

    char path[640];
    pid_path(path, sizeof(path), data_dir, service);
    mkdir_parents(path);
    FILE *pf = fopen(path, "w");
    if (pf == NULL) return -1;
    fprintf(pf, "%d\n", (int)pid);
    fclose(pf);
    qc_supervisor_write_state(data_dir);
    return 0;
}

int qc_supervisor_stop(const char *data_dir, const char *service) {
    if (data_dir == NULL || service == NULL || !known_service(service)) return -1;
    const int pid = read_pid(data_dir, service);
    if (pid <= 0) return -1;
    int rc = 0;
    if (kill(pid, SIGTERM) != 0 && errno != ESRCH) rc = -1;
    char path[640];
    pid_path(path, sizeof(path), data_dir, service);
    remove(path);
    qc_supervisor_write_state(data_dir);
    return rc;
}
