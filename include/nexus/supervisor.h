/* Process supervisor for background services (replaces python/scripts/supervisor.py).
 * Services: nexus (engine), hivemind (statarb daemon), surveillance (flag watchdog).
 * PIDs live in <data_dir>/runtime/<service>.pid and are mirrored to
 * <data_dir>/runtime/supervisor.json; logs go to <data_dir>/runtime/<service>.log.
 */
#ifndef NEXUS_SUPERVISOR_H
#define NEXUS_SUPERVISOR_H

/* root is the project working directory for the child. Returns 0 on success
 * (including already running), -1 on spawn/write failure. */
int qc_supervisor_start(const char *root, const char *data_dir, const char *service);

/* Sends SIGTERM to the service. Returns 0 on success, -1 if not running. */
int qc_supervisor_stop(const char *data_dir, const char *service);

/* Returns 1 if the recorded PID is alive, else 0; pid_out optional. */
int qc_supervisor_status(const char *data_dir, const char *service, int *pid_out);

/* Writes {"<service>":{"pid":N},...} for all recorded PIDs. */
void qc_supervisor_write_state(const char *data_dir);

#endif /* NEXUS_SUPERVISOR_H */
