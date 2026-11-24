/*
 * serial_mux — TCP-to-Serial multiplexer
 *
 * Opens a serial port and listens on a localhost TCP port.
 * Multiple clients can connect simultaneously. Serial data is
 * broadcast to all clients; data from any client is forwarded to serial.
 *
 * Usage: serial_mux <serial_port> <baud> <tcp_port> [--log <logfile>]
 *
 * Build: gcc -O2 -o serial_mux serial_mux.c
 */

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define MAX_CLIENTS 8
#define BUF_SIZE 4096
#define INI_LINE_MAX 256
#define SERIAL_REOPEN_INTERVAL_S 2

#define IGNORE_RESULT(x) do { if (x) {} } while(0)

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
    char self[1024];
    ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (len > 0) {
        self[len] = '\0';
        /* Find last '/' to get directory */
        char *slash = strrchr(self, '/');
        if (slash) {
            *slash = '\0';
            snprintf(out, out_sz, "%s/%s", self, given);
            return;
        }
    }
    snprintf(out, out_sz, "%s", given);
}

static volatile int g_running = 1;
static int g_clients[MAX_CLIENTS];
static int g_num_clients = 0;

static void sig_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

static speed_t baud_to_speed(int baud)
{
    switch (baud) {
    case 9600:   return B9600;
    case 19200:  return B19200;
    case 38400:  return B38400;
    case 57600:  return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
    case 460800: return B460800;
    case 921600: return B921600;
    default:     return B115200;
    }
}

static int open_serial(const char *path, int baud)
{
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0)
        return -1;

    struct termios tty;
    memset(&tty, 0, sizeof(tty));
    if (tcgetattr(fd, &tty) != 0) {
        close(fd);
        return -1;
    }

    speed_t spd = baud_to_speed(baud);
    cfsetispeed(&tty, spd);
    cfsetospeed(&tty, spd);

    cfmakeraw(&tty);
    tty.c_cflag |= CLOCAL | CREAD;
    tty.c_cflag &= ~(PARENB | CSTOPB | CRTSCTS);
    tty.c_cflag &= ~CSIZE;
    tty.c_cflag |= CS8;
    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;

    tcsetattr(fd, TCSANOW, &tty);
    tcflush(fd, TCIOFLUSH);

    return fd;
}

static int create_listen_socket(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    if (listen(fd, 4) < 0) {
        close(fd);
        return -1;
    }

    return fd;
}

static void remove_client(int epfd, int idx)
{
    epoll_ctl(epfd, EPOLL_CTL_DEL, g_clients[idx], NULL);
    close(g_clients[idx]);
    g_clients[idx] = g_clients[g_num_clients - 1];
    g_num_clients--;
}

static void broadcast_to_clients(int epfd, const char *buf, int len)
{
    for (int i = 0; i < g_num_clients; ) {
        ssize_t w = write(g_clients[i], buf, len);
        if (w < 0 && (errno == EPIPE || errno == ECONNRESET)) {
            remove_client(epfd, i);
        } else {
            i++;
        }
    }
}

static void log_data(FILE *logfp, const char *buf, int len)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    localtime_r(&ts.tv_sec, &tm);

    char prefix[32];
    snprintf(prefix, sizeof(prefix), "[%02d:%02d:%02d.%03ld] ",
             tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000);

    /* Write line by line with timestamps */
    const char *p = buf;
    const char *end = buf + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', end - p);
        if (nl) {
            fwrite(prefix, 1, strlen(prefix), logfp);
            fwrite(p, 1, nl - p + 1, logfp);
            p = nl + 1;
        } else {
            fwrite(prefix, 1, strlen(prefix), logfp);
            fwrite(p, 1, end - p, logfp);
            fputc('\n', logfp);
            p = end;
        }
    }
    fflush(logfp);
}

int main(int argc, char *argv[])
{
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <serial_port> <baud> <tcp_port> [--log <logfile>]\n", argv[0]);
        fprintf(stderr, "       %s --section <isp|mcu> [--config <ini>] [--log <logfile>]\n", argv[0]);
        return 1;
    }

    const char *serial_path = NULL;
    int baud = 0;
    int tcp_port = 0;
    const char *log_path = NULL;
    const char *config_path = NULL;
    const char *section = NULL;

    static char ini_resolved[1024];
    static char ini_serial[256];
    static char ini_baud[16];
    static char ini_port[16];

    /* Parse options */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--section") == 0 && i + 1 < argc)
            section = argv[++i];
        else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc)
            config_path = argv[++i];
        else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc)
            log_path = argv[++i];
    }

    if (section) {
        if (!config_path)
            config_path = "serial_mux.ini";
        resolve_ini_path(config_path, ini_resolved, sizeof(ini_resolved));

        if (ini_get(ini_resolved, section, "serial_port", ini_serial, sizeof(ini_serial)) != 0 ||
            ini_get(ini_resolved, section, "baud", ini_baud, sizeof(ini_baud)) != 0 ||
            ini_get(ini_resolved, section, "tcp_port", ini_port, sizeof(ini_port)) != 0) {
            fprintf(stderr, "Cannot read config from [%s] in %s\n", section, ini_resolved);
            return 1;
        }
        serial_path = ini_serial;
        baud = atoi(ini_baud);
        tcp_port = atoi(ini_port);
    } else {
        if (argc < 4 || argv[1][0] == '-') {
            fprintf(stderr, "Usage: %s <serial_port> <baud> <tcp_port> [--log <logfile>]\n", argv[0]);
            return 1;
        }
        serial_path = argv[1];
        baud = atoi(argv[2]);
        tcp_port = atoi(argv[3]);

        for (int i = 4; i < argc; i++) {
            if (strcmp(argv[i], "--log") == 0 && i + 1 < argc)
                log_path = argv[++i];
        }
    }

    signal(SIGINT, sig_handler);
    signal(SIGTERM, sig_handler);
    signal(SIGPIPE, SIG_IGN);

    FILE *logfp = NULL;
    if (log_path) {
        logfp = fopen(log_path, "a");
        if (!logfp) {
            fprintf(stderr, "Cannot open log file: %s\n", log_path);
            return 1;
        }
    }

    int serial_fd = open_serial(serial_path, baud);
    if (serial_fd < 0) {
        fprintf(stderr, "Cannot open serial port %s: %s\n", serial_path, strerror(errno));
        fprintf(stderr, "Will retry every %ds...\n", SERIAL_REOPEN_INTERVAL_S);
    }

    int listen_fd = create_listen_socket(tcp_port);
    if (listen_fd < 0) {
        fprintf(stderr, "Cannot bind to port %d: %s\n", tcp_port, strerror(errno));
        if (serial_fd >= 0) close(serial_fd);
        return 1;
    }

    printf("serial_mux: %s @ %d → tcp://127.0.0.1:%d", serial_path, baud, tcp_port);
    if (logfp) printf(" [logging to %s]", log_path);
    printf("\n");
    fflush(stdout);

    int epfd = epoll_create1(0);
    struct epoll_event ev;

    ev.events = EPOLLIN;
    ev.data.fd = listen_fd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, listen_fd, &ev);

    if (serial_fd >= 0) {
        ev.events = EPOLLIN;
        ev.data.fd = serial_fd;
        epoll_ctl(epfd, EPOLL_CTL_ADD, serial_fd, &ev);
    }

    time_t last_serial_retry = 0;
    char buf[BUF_SIZE];
    struct epoll_event events[MAX_CLIENTS + 4];

    while (g_running) {
        /* Retry serial port if disconnected */
        if (serial_fd < 0) {
            time_t now = time(NULL);
            if (now - last_serial_retry >= SERIAL_REOPEN_INTERVAL_S) {
                last_serial_retry = now;
                serial_fd = open_serial(serial_path, baud);
                if (serial_fd >= 0) {
                    ev.events = EPOLLIN;
                    ev.data.fd = serial_fd;
                    epoll_ctl(epfd, EPOLL_CTL_ADD, serial_fd, &ev);
                    fprintf(stderr, "serial_mux: %s reopened\n", serial_path);
                }
            }
        }

        int nfds = epoll_wait(epfd, events, MAX_CLIENTS + 4, 500);
        if (nfds < 0) {
            if (errno == EINTR) continue;
            break;
        }

        for (int i = 0; i < nfds; i++) {
            int fd = events[i].data.fd;

            if (fd == listen_fd) {
                /* New client connection */
                int cfd = accept(listen_fd, NULL, NULL);
                if (cfd < 0) continue;
                if (g_num_clients >= MAX_CLIENTS) {
                    const char *msg = "serial_mux: max clients reached\r\n";
                    IGNORE_RESULT(write(cfd, msg, strlen(msg)));
                    close(cfd);
                    continue;
                }
                fcntl(cfd, F_SETFL, O_NONBLOCK);
                ev.events = EPOLLIN;
                ev.data.fd = cfd;
                epoll_ctl(epfd, EPOLL_CTL_ADD, cfd, &ev);
                g_clients[g_num_clients++] = cfd;
            }
            else if (fd == serial_fd) {
                /* Data from serial → broadcast to clients + log */
                ssize_t n = read(serial_fd, buf, BUF_SIZE);
                if (n > 0) {
                    broadcast_to_clients(epfd, buf, n);
                    if (logfp) log_data(logfp, buf, n);
                } else if (n == 0 || (n < 0 && errno != EAGAIN)) {
                    /* Serial port lost */
                    epoll_ctl(epfd, EPOLL_CTL_DEL, serial_fd, NULL);
                    close(serial_fd);
                    serial_fd = -1;
                    fprintf(stderr, "serial_mux: %s lost, will retry\n", serial_path);
                }
            }
            else {
                /* Data from a client → forward to serial */
                ssize_t n = read(fd, buf, BUF_SIZE);
                if (n > 0) {
                    if (serial_fd >= 0)
                        IGNORE_RESULT(write(serial_fd, buf, n));
                } else if (n == 0 || (n < 0 && errno != EAGAIN)) {
                    /* Client disconnected */
                    for (int j = 0; j < g_num_clients; j++) {
                        if (g_clients[j] == fd) {
                            remove_client(epfd, j);
                            break;
                        }
                    }
                }
            }
        }
    }

    /* Cleanup */
    for (int i = 0; i < g_num_clients; i++)
        close(g_clients[i]);
    if (serial_fd >= 0) close(serial_fd);
    close(listen_fd);
    close(epfd);
    if (logfp) fclose(logfp);

    printf("serial_mux: stopped\n");
    return 0;
}
