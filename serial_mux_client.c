/*
 * serial_mux_client — connects to serial_mux TCP port
 *
 * Interactive mode: stdin → serial_mux → serial, serial → serial_mux → stdout
 * Can also send a single command and read back response (--cmd mode).
 *
 * Usage:
 *   serial_mux_client <host> <port>              # interactive
 *   serial_mux_client <host> <port> --cmd "text" # send text, print response, exit
 *   serial_mux_client --config serial_mux.ini --section isp   # read host/port from INI
 *
 * Build: gcc -O2 -o serial_mux_client serial_mux_client.c
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#define BUF_SIZE 4096
#define INI_LINE_MAX 256

static int ini_get(const char *path, const char *section, const char *key, char *out, int out_sz)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char line[INI_LINE_MAX];
    int in_section = 0;

    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '\n') continue;

        if (*p == '[') {
            char *end = strchr(p, ']');
            if (end) {
                *end = '\0';
                in_section = (strcmp(p + 1, section) == 0);
            }
            continue;
        }

        if (!in_section) continue;

        char *eq = strchr(p, '=');
        if (!eq) continue;

        *eq = '\0';
        char *k = p;
        while (*k == ' ' || *k == '\t') k++;
        char *kend = eq - 1;
        while (kend > k && (*kend == ' ' || *kend == '\t')) kend--;
        *(kend + 1) = '\0';

        if (strcmp(k, key) != 0) continue;

        char *v = eq + 1;
        while (*v == ' ' || *v == '\t') v++;
        char *vend = v + strlen(v) - 1;
        while (vend > v && (*vend == '\n' || *vend == '\r' || *vend == ' ')) vend--;
        *(vend + 1) = '\0';

        snprintf(out, out_sz, "%s", v);
        fclose(f);
        return 0;
    }

    fclose(f);
    return -1;
}

static void resolve_ini_path(const char *given, char *out, int out_sz)
{
    if (given[0] == '/') {
        snprintf(out, out_sz, "%s", given);
        return;
    }
    /* Relative to the binary's directory */
    char self[1024];
    ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (len > 0) {
        self[len] = '\0';
        char *dir = dirname(self);
        snprintf(out, out_sz, "%s/%s", dir, given);
    } else {
        snprintf(out, out_sz, "%s", given);
    }
}

static volatile int g_running = 1;
static struct termios g_orig_termios;
static int g_tty_raw = 0;

static void sig_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

static void restore_terminal(void)
{
    if (g_tty_raw)
        tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_termios);
}

static void set_raw_terminal(void)
{
    if (!isatty(STDIN_FILENO))
        return;

    tcgetattr(STDIN_FILENO, &g_orig_termios);
    atexit(restore_terminal);

    struct termios raw = g_orig_termios;
    raw.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN);
    raw.c_iflag &= ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    raw.c_oflag &= ~OPOST;
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 1;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    g_tty_raw = 1;
}

static int connect_to_mux(const char *host, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
    };

    if (inet_pton(AF_INET, host, &addr.sin_addr) <= 0) {
        close(fd);
        return -1;
    }

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    return fd;
}

static int run_interactive(int sock_fd)
{
    set_raw_terminal();

    fcntl(sock_fd, F_SETFL, O_NONBLOCK);
    if (isatty(STDIN_FILENO))
        fcntl(STDIN_FILENO, F_SETFL, O_NONBLOCK);

    struct pollfd fds[2];
    fds[0].fd = sock_fd;
    fds[0].events = POLLIN;
    fds[1].fd = STDIN_FILENO;
    fds[1].events = POLLIN;

    char buf[BUF_SIZE];

    while (g_running) {
        int ret = poll(fds, 2, 200);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (fds[0].revents & POLLIN) {
            ssize_t n = read(sock_fd, buf, BUF_SIZE);
            if (n <= 0) {
                if (n == 0 || errno != EAGAIN) {
                    fprintf(stderr, "\r\nConnection closed by server\r\n");
                    return 1;
                }
            } else {
                write(STDOUT_FILENO, buf, n);
            }
        }

        if (fds[0].revents & (POLLERR | POLLHUP)) {
            fprintf(stderr, "\r\nConnection lost\r\n");
            return 1;
        }

        if (fds[1].revents & POLLIN) {
            ssize_t n = read(STDIN_FILENO, buf, BUF_SIZE);
            if (n <= 0) {
                if (n == 0) break;
                if (errno != EAGAIN) break;
            } else {
                /* Ctrl+] to disconnect */
                if (n == 1 && buf[0] == 0x1d) {
                    fprintf(stderr, "\r\nDisconnected (Ctrl+])\r\n");
                    return 0;
                }
                write(sock_fd, buf, n);
            }
        }
    }

    return 0;
}

static int run_cmd(int sock_fd, const char *cmd, int timeout_ms)
{
    ssize_t len = strlen(cmd);
    if (write(sock_fd, cmd, len) != len) {
        fprintf(stderr, "Failed to send command\n");
        return 1;
    }

    fcntl(sock_fd, F_SETFL, O_NONBLOCK);

    struct pollfd pfd = { .fd = sock_fd, .events = POLLIN };
    char buf[BUF_SIZE];
    int elapsed = 0;
    int interval = 50;

    while (elapsed < timeout_ms) {
        int ret = poll(&pfd, 1, interval);
        if (ret > 0 && (pfd.revents & POLLIN)) {
            ssize_t n = read(sock_fd, buf, BUF_SIZE);
            if (n > 0) {
                write(STDOUT_FILENO, buf, n);
                elapsed = 0;
            } else if (n == 0) {
                break;
            }
        } else if (ret == 0) {
            elapsed += interval;
        } else {
            if (errno != EINTR) break;
        }
    }

    return 0;
}

int main(int argc, char *argv[])
{
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <host> <port> [--cmd \"text\" [--timeout ms]]\n", argv[0]);
        fprintf(stderr, "       %s --config <ini> --section <isp|mcu> [--cmd ...]\n", argv[0]);
        fprintf(stderr, "       %s --section <isp|mcu> [--cmd ...]  (uses serial_mux.ini next to binary)\n", argv[0]);
        fprintf(stderr, "\nInteractive mode: Ctrl+] to disconnect\n");
        return 1;
    }

    const char *host = NULL;
    int port = 0;
    const char *cmd = NULL;
    int timeout_ms = 1000;
    const char *config_path = NULL;
    const char *section = NULL;

    /* First pass: look for --config / --section */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--config") == 0 && i + 1 < argc)
            config_path = argv[++i];
        else if (strcmp(argv[i], "--section") == 0 && i + 1 < argc)
            section = argv[++i];
        else if (strcmp(argv[i], "--cmd") == 0 && i + 1 < argc)
            cmd = argv[++i];
        else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc)
            timeout_ms = atoi(argv[++i]);
    }

    static char ini_resolved[1024];
    static char ini_host[128];
    static char ini_port[16];

    if (section) {
        if (!config_path)
            config_path = "serial_mux.ini";
        resolve_ini_path(config_path, ini_resolved, sizeof(ini_resolved));

        if (ini_get(ini_resolved, section, "tcp_host", ini_host, sizeof(ini_host)) == 0)
            host = ini_host;
        if (ini_get(ini_resolved, section, "tcp_port", ini_port, sizeof(ini_port)) == 0)
            port = atoi(ini_port);

        if (!host || !port) {
            fprintf(stderr, "Cannot read host/port from [%s] in %s\n", section, ini_resolved);
            return 1;
        }
    } else {
        /* Positional: host port */
        if (argc < 3 || argv[1][0] == '-') {
            fprintf(stderr, "Usage: %s <host> <port> [--cmd \"text\" [--timeout ms]]\n", argv[0]);
            return 1;
        }
        host = argv[1];
        port = atoi(argv[2]);

        for (int i = 3; i < argc; i++) {
            if (strcmp(argv[i], "--cmd") == 0 && i + 1 < argc)
                cmd = argv[++i];
            else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc)
                timeout_ms = atoi(argv[++i]);
        }
    }

    signal(SIGINT, sig_handler);
    signal(SIGTERM, sig_handler);
    signal(SIGPIPE, SIG_IGN);

    int sock_fd = connect_to_mux(host, port);
    if (sock_fd < 0) {
        fprintf(stderr, "Cannot connect to %s:%d: %s\n", host, port, strerror(errno));
        return 1;
    }

    fprintf(stderr, "Connected to serial_mux at %s:%d\n", host, port);

    int rc;
    if (cmd)
        rc = run_cmd(sock_fd, cmd, timeout_ms);
    else
        rc = run_interactive(sock_fd);

    close(sock_fd);
    return rc;
}
