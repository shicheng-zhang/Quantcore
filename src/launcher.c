/* QuantCore one-command launcher.
 *
 * Usage:
 *   quantcore-run [--port N] [--host H] [--no-browser] [--help]
 *
 * What it does:
 *   1. Finds the project folder (from the binary path, QUANTCORE_ROOT, or cwd).
 *   2. Starts "quantcore serve" on the first free port (default 8000).
 *   3. Waits until /api/health answers.
 *   4. Opens the web UI in the browser, if one is available.
 *   5. Stops the server cleanly on Ctrl+C.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_child = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
    if (g_child > 0) kill((pid_t)g_child, SIGINT);
}

static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int dir_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void dir_of(const char *path, char *out, size_t cap) {
    const char *slash = strrchr(path, '/');
    if (slash == NULL) {
        snprintf(out, cap, ".");
        return;
    }
    if (slash == path) {
        snprintf(out, cap, "/");
        return;
    }
    size_t n = (size_t)(slash - path);
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n);
    out[n] = '\0';
}

static int mkdir_p(const char *path) {
    char buf[PATH_MAX];
    if (snprintf(buf, sizeof(buf), "%s", path) >= (int)sizeof(buf)) return -1;
    for (char *p = buf + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

static int valid_root(const char *root) {
    char path[PATH_MAX];
    if (root == NULL || root[0] == '\0') return 0;
    if (snprintf(path, sizeof(path), "%s/web/static/pages", root) >= (int)sizeof(path)) return 0;
    if (snprintf(path, sizeof(path), "%s/data", root) >= (int)sizeof(path)) return 0;
    char pages[PATH_MAX];
    if (snprintf(pages, sizeof(pages), "%s/web/static/pages", root) >= (int)sizeof(pages)) return 0;
    if (!dir_exists(pages)) return 0;
    if (snprintf(path, sizeof(path), "%s/data", root) >= (int)sizeof(path)) return 0;
    return dir_exists(path);
}

/* Finds the project root: QUANTCORE_ROOT, then a few levels above the binary
 * (build/quantcore-run -> project), then the current directory. */
static int find_root(char *out, size_t cap) {
    const char *env = getenv("QUANTCORE_ROOT");
    if (env != NULL && env[0] != '\0' && valid_root(env)) {
        snprintf(out, cap, "%s", env);
        return 0;
    }
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char dir[PATH_MAX];
        dir_of(exe, dir, sizeof(dir));
        for (int i = 0; i < 5; ++i) {
            if (valid_root(dir)) {
                snprintf(out, cap, "%s", dir);
                return 0;
            }
            if (strcmp(dir, "/") == 0 || strcmp(dir, ".") == 0) break;
            char up[PATH_MAX];
            dir_of(dir, up, sizeof(up));
            snprintf(dir, sizeof(dir), "%s", up);
        }
    }
    if (valid_root(".")) {
        snprintf(out, cap, ".");
        return 0;
    }
    return -1;
}

static const char *connect_host(const char *host) {
    if (host == NULL || host[0] == '\0') return "127.0.0.1";
    if (strcmp(host, "0.0.0.0") == 0 || strcmp(host, "::") == 0) return "127.0.0.1";
    struct in_addr a;
    return inet_pton(AF_INET, host, &a) == 1 ? host : "127.0.0.1";
}

static int port_is_free(const char *host, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    const char *h = connect_host(host);
    if (inet_pton(AF_INET, h, &addr.sin_addr) != 1) addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int ok = bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0;
    close(fd);
    return ok;
}

static int pick_port(const char *host, int wanted, int *out) {
    for (int p = wanted; p <= wanted + 20 && p <= 65535; ++p) {
        if (port_is_free(host, p)) {
            *out = p;
            return 0;
        }
    }
    return -1;
}

static int http_health(const char *host, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, connect_host(host), &addr.sin_addr) != 1) {
        close(fd);
        return 0;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int ok = 0;
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        ok = 1;
    } else if (errno == EINPROGRESS) {
        struct pollfd pfd = { .fd = fd, .events = POLLOUT };
        if (poll(&pfd, 1, 400) == 1) {
            int err = 0;
            socklen_t len = sizeof(err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0) ok = 1;
        }
    }
    if (!ok) {
        close(fd);
        return 0;
    }
    const char *req = "GET /api/health HTTP/1.0\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    size_t req_len = strlen(req);
    ssize_t sent = write(fd, req, req_len);
    if (sent != (ssize_t)req_len) {
        close(fd);
        return 0;
    }
    char buf[1024];
    size_t used = 0;
    for (int tries = 0; tries < 10 && used + 1 < sizeof(buf); ++tries) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 200);
        if (pr <= 0) break;
        ssize_t r = read(fd, buf + used, sizeof(buf) - 1 - used);
        if (r <= 0) break;
        used += (size_t)r;
    }
    close(fd);
    buf[used] = '\0';
    const int status_ok = strstr(buf, " 200 ") != NULL;
    const int health_ok = strstr(buf, "\"status\":\"ok\"") != NULL;
    return status_ok && health_ok;
}

static int in_path(const char *cmd) {
    const char *path = getenv("PATH");
    if (path == NULL) return 0;
    const char *p = path;
    while (*p != '\0') {
        const char *colon = strchr(p, ':');
        size_t len = colon != NULL ? (size_t)(colon - p) : strlen(p);
        char full[PATH_MAX];
        if (len > 0 && len + strlen(cmd) + 2 < sizeof(full)) {
            memcpy(full, p, len);
            full[len] = '/';
            snprintf(full + len + 1, sizeof(full) - len - 1, "%s", cmd);
            if (access(full, X_OK) == 0 && file_exists(full)) return 1;
        }
        if (colon == NULL) break;
        p = colon + 1;
    }
    return 0;
}

static pid_t spawn_detached(const char *cmd, const char *arg) {
    pid_t first = fork();
    if (first != 0) return first;
    setsid();
    pid_t second = fork();
    if (second != 0) _exit(0);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > 2) close(devnull);
    }
    execlp(cmd, cmd, arg, (char *)NULL);
    _exit(127);
}

static int open_browser(const char *url) {
    const char *cands[3];
    int n = 0;
    if (getenv("DISPLAY") != NULL || getenv("WAYLAND_DISPLAY") != NULL) cands[n++] = "xdg-open";
    cands[n++] = "wslview";
    cands[n++] = "open";
    for (int i = 0; i < n; ++i) {
        if (!in_path(cands[i])) continue;
        pid_t p = spawn_detached(cands[i], url);
        if (p > 0) {
            waitpid(p, NULL, 0);
            return 1;
        }
    }
    return 0;
}

static void usage(FILE *out) {
    fprintf(out,
            "QuantCore launcher\n"
            "Usage: quantcore-run [options]\n"
            "  --port N       port to use (default 8000; moves up if busy)\n"
            "  --host H       address to listen on (default 127.0.0.1)\n"
            "  --no-browser   do not open a browser\n"
            "  --help         show this help\n");
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    int port_wanted = 8000;
    int use_browser = 1;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--no-browser") == 0) {
            use_browser = 0;
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port_wanted = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
            host = argv[++i];
        } else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            usage(stderr);
            return 2;
        }
    }
    if (port_wanted <= 0 || port_wanted > 65535) {
        fprintf(stderr, "invalid port\n");
        return 2;
    }

    char root[PATH_MAX];
    if (find_root(root, sizeof(root)) != 0) {
        fprintf(stderr, "quantcore-run: cannot find the project folder.\n"
                        "Run it from the project folder, or set QUANTCORE_ROOT.\n");
        return 1;
    }
    if (chdir(root) != 0) {
        fprintf(stderr, "quantcore-run: cannot enter %s: %s\n", root, strerror(errno));
        return 1;
    }

    char exe[PATH_MAX];
    ssize_t exe_len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    char server[PATH_MAX];
    if (exe_len > 0) {
        exe[exe_len] = '\0';
        char dir[PATH_MAX];
        dir_of(exe, dir, sizeof(dir));
        const size_t dl = strlen(dir);
        const char *suffix = "/quantcore";
        server[0] = '\0';
        if (dl + strlen(suffix) + 1 <= sizeof(server)) {
            memcpy(server, dir, dl);
            memcpy(server + dl, suffix, strlen(suffix) + 1);
            if (access(server, X_OK) != 0) server[0] = '\0';
        }
    } else {
        server[0] = '\0';
    }
    if (server[0] == '\0') {
        snprintf(server, sizeof(server), "build/quantcore");
        if (access(server, X_OK) != 0) {
            fprintf(stderr, "quantcore-run: server binary not found. Build it with: make\n");
            return 1;
        }
    }

    int port = port_wanted;
    if (pick_port(host, port_wanted, &port) != 0) {
        fprintf(stderr, "quantcore-run: no free port near %d\n", port_wanted);
        return 1;
    }
    if (port != port_wanted) printf("Port %d is busy, so I will use port %d.\n", port_wanted, port);
    if (mkdir_p("data/runtime") != 0) {
        fprintf(stderr, "quantcore-run: cannot create data/runtime\n");
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    pid_t child = fork();
    if (child < 0) {
        fprintf(stderr, "quantcore-run: cannot start the server: %s\n", strerror(errno));
        return 1;
    }
    if (child == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        int logfd = open("data/runtime/server.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (logfd >= 0) {
            dup2(logfd, STDOUT_FILENO);
            dup2(logfd, STDERR_FILENO);
            if (logfd > 2) close(logfd);
        }
        execl(server, "quantcore", "serve", "--host", host, "--port", port_str, "--data", "data",
              "--web", "web", (char *)NULL);
        _exit(127);
    }
    g_child = child;

    int ready = 0;
    int status = 0;
    for (int i = 0; i < 100; ++i) {
        if (http_health(host, port)) {
            ready = 1;
            break;
        }
        pid_t r = waitpid(child, &status, WNOHANG);
        if (r == child) {
            g_child = 0;
            break;
        }
        usleep(100000);
    }
    if (!ready) {
        fprintf(stderr, "quantcore-run: the server did not start.\n"
                        "See data/runtime/server.log for details.\n");
        if (g_child > 0) {
            kill(child, SIGTERM);
            waitpid(child, &status, 0);
            g_child = 0;
        }
        return 1;
    }

    char url[128];
    snprintf(url, sizeof(url), "http://%s:%d/", connect_host(host), port);
    printf("QuantCore is running.\n");
    printf("  Address: %s\n", url);
    printf("  Log:     data/runtime/server.log\n");
    if (use_browser && !g_stop) {
        if (open_browser(url)) printf("  Opened the address in your browser.\n");
        else printf("  Open the address in your browser.\n");
    }
    printf("  Stop:    press Ctrl+C\n");
    fflush(stdout);

    while (!g_stop && g_child > 0) {
        pid_t r = waitpid(child, &status, WNOHANG);
        if (r == child) {
            g_child = 0;
            break;
        }
        usleep(100000);
    }
    if (g_child > 0) {
        kill(child, SIGINT);
        waitpid(child, &status, 0);
        g_child = 0;
    }
    printf("QuantCore stopped.\n");
    return 0;
}
