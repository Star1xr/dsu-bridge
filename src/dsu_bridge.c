#define _GNU_SOURCE

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define DSU_PROTOCOL_VERSION 1001u
#define DSU_HEADER_SIZE 16u
#define DSU_MIN_PACKET_SIZE 20u
#define DSU_PAD_PACKET_SIZE 100u
#define DSU_PAD_DECLARED_LEN (DSU_PAD_PACKET_SIZE - DSU_HEADER_SIZE)

#define DSU_MSG_VERSION 0x100000u
#define DSU_MSG_LIST_PORTS 0x100001u
#define DSU_MSG_PAD_DATA 0x100002u
#define DSU_MSG_RUMBLE_INFO 0x110001u
#define DSU_MSG_RUMBLE_SET 0x110002u

#define REQUEST_VERSION_SIZE 20u
#define REQUEST_LIST_PORTS_SIZE 28u
#define REQUEST_PAD_DATA_SIZE 28u
#define REQUEST_DECLARED_LEN 12u

#define REQUEST_INTERVAL_MS 1000u
#define CREATE_SETTLE_MS 300u

#define ACCEL_SCALE 8192.0
#define ACCEL_MIN (-32768)
#define ACCEL_MAX 32768
#define GYRO_SCALE 1024.0
#define GYRO_MIN (-2097152)
#define GYRO_MAX 2097152

enum face_layout {
    FACE_LAYOUT_DS4,
    FACE_LAYOUT_CANONICAL,
};

enum gp_key_index {
    GP_KEY_A,
    GP_KEY_B,
    GP_KEY_X,
    GP_KEY_Y,
    GP_KEY_L1,
    GP_KEY_R1,
    GP_KEY_SELECT,
    GP_KEY_START,
    GP_KEY_MODE,
    GP_KEY_L3,
    GP_KEY_R3,
    GP_KEY_COUNT,
};

enum gp_axis_index {
    GP_AXIS_LX,
    GP_AXIS_LY,
    GP_AXIS_L2,
    GP_AXIS_RX,
    GP_AXIS_RY,
    GP_AXIS_R2,
    GP_AXIS_HATX,
    GP_AXIS_HATY,
    GP_AXIS_COUNT,
};

enum motion_axis_index {
    MOTION_ACC_X,
    MOTION_ACC_Y,
    MOTION_ACC_Z,
    MOTION_GYRO_X,
    MOTION_GYRO_Y,
    MOTION_GYRO_Z,
    MOTION_AXIS_COUNT,
};

static const int gp_key_codes[GP_KEY_COUNT] = {
    BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST,
    BTN_TL, BTN_TR, BTN_SELECT, BTN_START,
    BTN_MODE, BTN_THUMBL, BTN_THUMBR,
};

static const char *const gp_key_names[GP_KEY_COUNT] = {
    "BTN_SOUTH", "BTN_EAST", "BTN_NORTH", "BTN_WEST",
    "BTN_TL", "BTN_TR", "BTN_SELECT", "BTN_START",
    "BTN_MODE", "BTN_THUMBL", "BTN_THUMBR",
};

static const int gp_axis_codes[GP_AXIS_COUNT] = {
    ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_HAT0X, ABS_HAT0Y,
};

static const char *const gp_axis_names[GP_AXIS_COUNT] = {
    "ABS_X", "ABS_Y", "ABS_Z", "ABS_RX",
    "ABS_RY", "ABS_RZ", "ABS_HAT0X", "ABS_HAT0Y",
};

static const int motion_axis_codes[MOTION_AXIS_COUNT] = {
    ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ,
};

struct options {
    uint16_t listen_port;
    bool has_target;
    struct sockaddr_in target_addr;
    uint16_t target_port;
    uint8_t slot;
    bool slot_auto;
    int timeout_ms;
    enum face_layout face_layout;
    bool no_motion;
    bool dump;
    bool dump_all;
    bool dry_run;
    unsigned int invert_accel_mask;
    unsigned int invert_gyro_mask;
};

struct gamepad_state {
    bool keys[GP_KEY_COUNT];
    int32_t axes[GP_AXIS_COUNT];
};

struct bridge {
    struct options opts;
    int udp_fd;
    int gamepad_fd;
    int motion_fd;
    bool motion_enabled;
    bool pad_active;
    uint64_t last_pad_seen_ms;
    uint64_t next_request_ms;
    uint64_t last_send_error_ms;
    uint64_t last_slot_warn_ms;
    uint32_t suppressed_slot_warnings;
    uint64_t last_motion_error_ms;
    uint64_t last_motion_log_ms;
    bool have_last_dump;
    uint64_t last_dump_hash;
    uint64_t last_dump_ms;
    uint32_t suppressed_dump_count;
    uint32_t source_uid;
    bool slot_locked;
    uint8_t active_slot;
    struct gamepad_state pad_prev;
    int32_t motion_prev[MOTION_AXIS_COUNT];
};

static volatile sig_atomic_t g_stop = 0;

static void log_msg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
}

static void print_usage(FILE *out) {
    fprintf(out,
            "Usage: dsu_bridge [OPTIONS]\n"
            "\n"
            "Native DSU/Cemuhook UDP receiver for a uinput virtual Xbox gamepad\n"
            "and a separate virtual DS4 motion sensor device.\n"
            "\n"
            "Options:\n"
            "  --listen-port N       UDP port to receive DSU packets on (default 26760)\n"
            "  --target IPV4         Actively poll this DSU server/IPv4 address\n"
            "  --target-port N       Target UDP port for active polling (default 26760)\n"
            "  --slot N              Controller slot 0..3 (default auto)\n"
            "  --timeout-ms N        Release gamepad after inactivity; 0 disables (default 1000)\n"
            "  --face-layout MODE    ds4 or canonical (default ds4)\n"
            "  --no-motion           Do not create or update the virtual motion sensor\n"
            "  --invert-accel LIST   Comma-separated accelerometer axes: x,y,z\n"
            "  --invert-gyro LIST    Comma-separated gyro axes: x,y,z or pitch,yaw,roll\n"
            "  --dump                Print decoded packets (identical datagrams rate-limited)\n"
            "  --dump-all            Print every decoded packet\n"
            "  --dry-run             Parse/translate/log without opening /dev/uinput\n"
            "  -h, --help            Show this help\n");
}

static void sleep_ms(unsigned int ms) {
    struct timespec req;
    req.tv_sec = (time_t)(ms / 1000u);
    req.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&req, &req) != 0 && errno == EINTR) {
    }
}

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static uint16_t read_u16le(const uint8_t *p) {
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}

static uint32_t read_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64le(const uint8_t *p) {
    return (uint64_t)read_u32le(p) | ((uint64_t)read_u32le(p + 4) << 32);
}

static float read_floatle(const uint8_t *p) {
    uint32_t bits = read_u32le(p);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static void write_u16le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void write_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint32_t dsu_crc32(const uint8_t *packet, size_t len) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        uint8_t byte = (i >= 8u && i < 12u) ? 0u : packet[i];
        crc ^= (uint32_t)byte;
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ 0xedb88320u;
            } else {
                crc >>= 1;
            }
        }
    }
    return ~crc;
}

static uint64_t fnv1a64(const uint8_t *data, size_t len) {
    uint64_t hash = 1469598103934665603ULL;
    for (size_t i = 0; i < len; i++) {
        hash ^= (uint64_t)data[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static uint32_t random_u32(void) {
    uint32_t value = 0;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, &value, sizeof(value));
        close(fd);
        if (n == (ssize_t)sizeof(value) && value != 0) {
            return value;
        }
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    value = (uint32_t)ts.tv_sec ^ (uint32_t)ts.tv_nsec ^
            ((uint32_t)getpid() << 16);
    return value ? value : 0xc0ffee01u;
}

static bool parse_long_range(const char *text, long min_value, long max_value,
                             long *out) {
    if (text == NULL || *text == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' ||
        value < min_value || value > max_value) {
        return false;
    }
    *out = value;
    return true;
}

static bool parse_axis_mask(const char *text, bool gyro, unsigned int *mask,
                            char *why, size_t why_len) {
    char copy[128];
    if (text == NULL || strlen(text) >= sizeof(copy)) {
        snprintf(why, why_len, "axis list is empty or too long");
        return false;
    }
    strcpy(copy, text);
    char *save = NULL;
    bool any = false;
    for (char *token = strtok_r(copy, ",", &save); token != NULL;
         token = strtok_r(NULL, ",", &save)) {
        any = true;
        if (strcasecmp(token, "x") == 0 ||
            (gyro && strcasecmp(token, "pitch") == 0)) {
            *mask |= 1u << 0;
        } else if (strcasecmp(token, "y") == 0 ||
                   (gyro && strcasecmp(token, "yaw") == 0)) {
            *mask |= 1u << 1;
        } else if (strcasecmp(token, "z") == 0 ||
                   (gyro && strcasecmp(token, "roll") == 0)) {
            *mask |= 1u << 2;
        } else {
            snprintf(why, why_len, "unknown axis '%s'", token);
            return false;
        }
    }
    if (!any) {
        snprintf(why, why_len, "axis list is empty");
        return false;
    }
    return true;
}

static int parse_args(int argc, char **argv, struct options *opts) {
    memset(opts, 0, sizeof(*opts));
    opts->listen_port = 26760;
    opts->target_port = 26760;
    opts->slot = 0;
    opts->slot_auto = true;
    opts->timeout_ms = 1000;
    opts->face_layout = FACE_LAYOUT_DS4;

    const char *target_text = NULL;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        long value = 0;
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(stdout);
            return 1;
        } else if (strcmp(arg, "--listen-port") == 0) {
            if (++i >= argc || !parse_long_range(argv[i], 1, 65535, &value)) {
                fprintf(stderr, "error: --listen-port requires 1..65535\n");
                return 2;
            }
            opts->listen_port = (uint16_t)value;
        } else if (strcmp(arg, "--target") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "error: --target requires an IPv4 address\n");
                return 2;
            }
            target_text = argv[i];
        } else if (strcmp(arg, "--target-port") == 0) {
            if (++i >= argc || !parse_long_range(argv[i], 1, 65535, &value)) {
                fprintf(stderr, "error: --target-port requires 1..65535\n");
                return 2;
            }
            opts->target_port = (uint16_t)value;
        } else if (strcmp(arg, "--slot") == 0) {
            if (++i >= argc || !parse_long_range(argv[i], 0, 3, &value)) {
                fprintf(stderr, "error: --slot requires 0..3\n");
                return 2;
            }
            opts->slot = (uint8_t)value;
            opts->slot_auto = false;
        } else if (strcmp(arg, "--timeout-ms") == 0) {
            if (++i >= argc || !parse_long_range(argv[i], 0, 86400000, &value)) {
                fprintf(stderr, "error: --timeout-ms requires 0..86400000\n");
                return 2;
            }
            opts->timeout_ms = (int)value;
        } else if (strcmp(arg, "--face-layout") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "error: --face-layout requires ds4 or canonical\n");
                return 2;
            }
            if (strcasecmp(argv[i], "ds4") == 0 ||
                strcasecmp(argv[i], "xbox") == 0) {
                opts->face_layout = FACE_LAYOUT_DS4;
            } else if (strcasecmp(argv[i], "canonical") == 0 ||
                       strcasecmp(argv[i], "spec") == 0) {
                opts->face_layout = FACE_LAYOUT_CANONICAL;
            } else {
                fprintf(stderr, "error: unknown face layout '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(arg, "--no-motion") == 0) {
            opts->no_motion = true;
        } else if (strcmp(arg, "--invert-accel") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "error: --invert-accel requires an axis list\n");
                return 2;
            }
            char why[128];
            if (!parse_axis_mask(argv[i], false, &opts->invert_accel_mask,
                                 why, sizeof(why))) {
                fprintf(stderr, "error: --invert-accel: %s\n", why);
                return 2;
            }
        } else if (strcmp(arg, "--invert-gyro") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "error: --invert-gyro requires an axis list\n");
                return 2;
            }
            char why[128];
            if (!parse_axis_mask(argv[i], true, &opts->invert_gyro_mask,
                                 why, sizeof(why))) {
                fprintf(stderr, "error: --invert-gyro: %s\n", why);
                return 2;
            }
        } else if (strcmp(arg, "--dump") == 0) {
            opts->dump = true;
        } else if (strcmp(arg, "--dump-all") == 0) {
            opts->dump = true;
            opts->dump_all = true;
        } else if (strcmp(arg, "--dry-run") == 0) {
            opts->dry_run = true;
        } else {
            fprintf(stderr, "error: unknown option '%s'\n", arg);
            return 2;
        }
    }

    if (target_text != NULL) {
        memset(&opts->target_addr, 0, sizeof(opts->target_addr));
        opts->target_addr.sin_family = AF_INET;
        opts->target_addr.sin_port = htons(opts->target_port);
        if (inet_pton(AF_INET, target_text, &opts->target_addr.sin_addr) != 1) {
            fprintf(stderr, "error: invalid IPv4 target '%s'\n", target_text);
            return 2;
        }
        opts->has_target = true;
    }
    return 0;
}

static void signal_handler(int signo) {
    (void)signo;
    g_stop = 1;
}

static void install_signal_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}

static bool uinput_write_event(int fd, uint16_t type, uint16_t code,
                               int32_t value) {
    if (fd < 0) {
        return true;
    }
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    const uint8_t *ptr = (const uint8_t *)&ev;
    size_t remaining = sizeof(ev);
    while (remaining > 0) {
        ssize_t n = write(fd, ptr, remaining);
        if (n > 0) {
            ptr += (size_t)n;
            remaining -= (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            if (poll(&pfd, 1, 50) > 0) {
                continue;
            }
        }
        int err = errno;
        log_msg("[uinput] write failed type=0x%x code=0x%x value=%d: %s",
                type, code, value, strerror(err));
        return false;
    }
    return true;
}

static void uinput_syn(int fd) {
    uinput_write_event(fd, EV_SYN, SYN_REPORT, 0);
}

static bool set_evbit(int fd, int ev) {
    if (ioctl(fd, UI_SET_EVBIT, (unsigned long)ev) < 0) {
        int err = errno;
        log_msg("[uinput] UI_SET_EVBIT(%#x) failed: %s", ev, strerror(err));
        return false;
    }
    return true;
}

static bool set_keybit(int fd, int key) {
    if (ioctl(fd, UI_SET_KEYBIT, (unsigned long)key) < 0) {
        int err = errno;
        log_msg("[uinput] UI_SET_KEYBIT(%#x) failed: %s", key, strerror(err));
        return false;
    }
    return true;
}

static bool set_absbit(int fd, int abs_code) {
    if (ioctl(fd, UI_SET_ABSBIT, (unsigned long)abs_code) < 0) {
        int err = errno;
        log_msg("[uinput] UI_SET_ABSBIT(%#x) failed: %s", abs_code,
                strerror(err));
        return false;
    }
    return true;
}

static bool set_abs_setup(int fd, uint16_t code, int32_t min_value,
                          int32_t max_value, int32_t fuzz, int32_t resolution) {
    struct uinput_abs_setup setup;
    memset(&setup, 0, sizeof(setup));
    setup.code = code;
    setup.absinfo.minimum = min_value;
    setup.absinfo.maximum = max_value;
    setup.absinfo.fuzz = fuzz;
    setup.absinfo.flat = 0;
    setup.absinfo.resolution = resolution;
    if (ioctl(fd, UI_ABS_SETUP, (unsigned long)&setup) < 0) {
        int err = errno;
        log_msg("[uinput] UI_ABS_SETUP(code=%#x) failed: %s", code,
                strerror(err));
        return false;
    }
    return true;
}

static bool uinput_finish_device(int fd, const char *name, uint16_t vendor,
                                 uint16_t product, uint16_t version) {
    struct uinput_setup setup;
    memset(&setup, 0, sizeof(setup));
    setup.id.bustype = BUS_USB;
    setup.id.vendor = vendor;
    setup.id.product = product;
    setup.id.version = version;
    snprintf(setup.name, sizeof(setup.name), "%s", name);
    if (ioctl(fd, UI_DEV_SETUP, (unsigned long)&setup) < 0) {
        int err = errno;
        log_msg("[uinput] UI_DEV_SETUP(%s) failed: %s", name, strerror(err));
        return false;
    }
    if (ioctl(fd, UI_DEV_CREATE, 0UL) < 0) {
        int err = errno;
        log_msg("[uinput] UI_DEV_CREATE(%s) failed: %s", name, strerror(err));
        return false;
    }
    char sysname[64];
    memset(sysname, 0, sizeof(sysname));
    if (ioctl(fd, UI_GET_SYSNAME(sizeof(sysname)), sysname) == 0) {
        log_msg("[uinput] created %s (sysname=%s)", name, sysname);
    } else {
        log_msg("[uinput] created %s", name);
    }
    return true;
}

static int open_uinput_fd(const char *label) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        int err = errno;
        log_msg("[error] cannot open /dev/uinput for %s: %s", label,
                strerror(err));
        log_msg("[hint] run under Shizuku/rish (uid=2000 with input/uhid groups), "
                "or use --dry-run for local testing.");
    }
    return fd;
}

static int create_gamepad_device(void) {
    int fd = open_uinput_fd("gamepad");
    if (fd < 0) {
        return -1;
    }
    bool ok = true;
    ok = set_evbit(fd, EV_KEY) && ok;
    ok = set_evbit(fd, EV_ABS) && ok;
    for (int i = 0; i < GP_KEY_COUNT && ok; i++) {
        ok = set_keybit(fd, gp_key_codes[i]);
    }
    for (int i = 0; i < GP_AXIS_COUNT && ok; i++) {
        ok = set_absbit(fd, gp_axis_codes[i]);
    }
    for (int i = 0; i < GP_AXIS_COUNT && ok; i++) {
        int32_t min_value = -32768;
        int32_t max_value = 32767;
        if (gp_axis_codes[i] == ABS_Z || gp_axis_codes[i] == ABS_RZ) {
            min_value = 0;
            max_value = 255;
        } else if (gp_axis_codes[i] == ABS_HAT0X ||
                   gp_axis_codes[i] == ABS_HAT0Y) {
            min_value = -1;
            max_value = 1;
        }
        ok = set_abs_setup(fd, (uint16_t)gp_axis_codes[i], min_value,
                           max_value, 0, 0) && ok;
    }
    if (ok) {
        ok = uinput_finish_device(fd, "DSU Virtual Gamepad", 0x045e, 0x028e,
                                  0x0100);
    }
    if (!ok) {
        close(fd);
        return -1;
    }
    return fd;
}

static int create_motion_device(void) {
    int fd = open_uinput_fd("motion sensor");
    if (fd < 0) {
        return -1;
    }
    bool ok = true;
    ok = set_evbit(fd, EV_ABS) && ok;
    if (ok && ioctl(fd, UI_SET_PROPBIT,
                    (unsigned long)INPUT_PROP_ACCELEROMETER) < 0) {
        int err = errno;
        log_msg("[uinput] UI_SET_PROPBIT(INPUT_PROP_ACCELEROMETER) failed: %s",
                strerror(err));
        ok = false;
    }
    for (int i = 0; i < MOTION_AXIS_COUNT && ok; i++) {
        ok = set_absbit(fd, motion_axis_codes[i]);
    }
    for (int i = 0; i < MOTION_AXIS_COUNT && ok; i++) {
        if (i <= MOTION_ACC_Z) {
            ok = set_abs_setup(fd, (uint16_t)motion_axis_codes[i],
                               ACCEL_MIN, ACCEL_MAX, 16,
                               (int32_t)ACCEL_SCALE) && ok;
        } else {
            ok = set_abs_setup(fd, (uint16_t)motion_axis_codes[i],
                               GYRO_MIN, GYRO_MAX, 16,
                               (int32_t)GYRO_SCALE) && ok;
        }
    }
    if (ok) {
        ok = uinput_finish_device(fd, "DSU Virtual Motion", 0x054c, 0x09cc,
                                  0x0100);
    }
    if (!ok) {
        close(fd);
        return -1;
    }
    return fd;
}

static void gamepad_emit_full_neutral(const struct bridge *b) {
    if (b->gamepad_fd < 0) {
        return;
    }
    for (int i = 0; i < GP_AXIS_COUNT; i++) {
        uinput_write_event(b->gamepad_fd, EV_ABS,
                           (uint16_t)gp_axis_codes[i], 0);
    }
    for (int i = 0; i < GP_KEY_COUNT; i++) {
        uinput_write_event(b->gamepad_fd, EV_KEY,
                           (uint16_t)gp_key_codes[i], 0);
    }
    uinput_syn(b->gamepad_fd);
}

static void motion_emit_full_neutral(const struct bridge *b) {
    if (b->motion_fd < 0) {
        return;
    }
    for (int i = 0; i < MOTION_AXIS_COUNT; i++) {
        uinput_write_event(b->motion_fd, EV_ABS,
                           (uint16_t)motion_axis_codes[i], 0);
    }
    uinput_syn(b->motion_fd);
}

static void gamepad_apply(struct bridge *b,
                          const struct gamepad_state *next_state) {
    bool changed = false;
    bool verbose = b->opts.dry_run || b->opts.dump || b->opts.dump_all;
    for (int i = 0; i < GP_KEY_COUNT; i++) {
        if (b->pad_prev.keys[i] != next_state->keys[i]) {
            int value = next_state->keys[i] ? 1 : 0;
            if (verbose) {
                log_msg("[key] %s=%d", gp_key_names[i], value);
            }
            uinput_write_event(b->gamepad_fd, EV_KEY,
                               (uint16_t)gp_key_codes[i], value);
            changed = true;
        }
    }
    for (int i = 0; i < GP_AXIS_COUNT; i++) {
        if (b->pad_prev.axes[i] != next_state->axes[i]) {
            if (verbose) {
                log_msg("[abs] %s=%d", gp_axis_names[i], next_state->axes[i]);
            }
            uinput_write_event(b->gamepad_fd, EV_ABS,
                               (uint16_t)gp_axis_codes[i],
                               next_state->axes[i]);
            changed = true;
        }
    }
    if (changed && b->gamepad_fd >= 0) {
        uinput_syn(b->gamepad_fd);
    }
    b->pad_prev = *next_state;
}

static void motion_apply_raw(struct bridge *b,
                             const int32_t raw[MOTION_AXIS_COUNT],
                             uint64_t now) {
    bool changed = false;
    for (int i = 0; i < MOTION_AXIS_COUNT; i++) {
        if (b->motion_prev[i] != raw[i]) {
            changed = true;
            uinput_write_event(b->motion_fd, EV_ABS,
                               (uint16_t)motion_axis_codes[i], raw[i]);
        }
    }
    if (!changed) {
        return;
    }
    if (b->opts.dry_run || b->opts.dump || b->opts.dump_all) {
        log_msg("[motion] raw accel=(%d,%d,%d) gyro=(%d,%d,%d)",
                raw[MOTION_ACC_X], raw[MOTION_ACC_Y], raw[MOTION_ACC_Z],
                raw[MOTION_GYRO_X], raw[MOTION_GYRO_Y], raw[MOTION_GYRO_Z]);
        b->last_motion_log_ms = now;
    }
    if (b->motion_fd >= 0) {
        uinput_syn(b->motion_fd);
    }
    memcpy(b->motion_prev, raw, sizeof(b->motion_prev));
}

static void motion_zero(struct bridge *b, uint64_t now) {
    if (!b->motion_enabled) {
        return;
    }
    int32_t zero[MOTION_AXIS_COUNT] = {0};
    motion_apply_raw(b, zero, now);
}

static void release_gamepad(struct bridge *b, uint64_t now,
                            const char *reason) {
    if (!b->pad_active) {
        return;
    }
    b->pad_active = false;
    log_msg("[pad] released reason=%s", reason);
    struct gamepad_state neutral;
    memset(&neutral, 0, sizeof(neutral));
    gamepad_apply(b, &neutral);
    motion_zero(b, now);
}

static int32_t stick_axis_value(uint8_t raw, bool invert) {
    int32_t value;
    if (raw > 128u) {
        value = ((int32_t)(raw - 128u) * 32767 + 63) / 127;
    } else if (raw < 128u) {
        value = ((int32_t)raw - 128) * 256;
    } else {
        value = 0;
    }
    if (invert) {
        value = -value;
    }
    if (value > 32767) {
        value = 32767;
    } else if (value < -32768) {
        value = -32768;
    }
    return value;
}

static void build_gamepad_state(const struct options *opts,
                                const uint8_t *packet,
                                struct gamepad_state *state) {
    memset(state, 0, sizeof(*state));
    uint8_t btn1 = packet[36];
    uint8_t btn2 = packet[37];

    bool dpad_left = (btn1 & 0x80u) != 0 || packet[44] >= 128u;
    bool dpad_down = (btn1 & 0x40u) != 0 || packet[45] >= 128u;
    bool dpad_right = (btn1 & 0x20u) != 0 || packet[46] >= 128u;
    bool dpad_up = (btn1 & 0x10u) != 0 || packet[47] >= 128u;

    bool face0 = (btn2 & 0x80u) != 0 || packet[48] >= 128u;
    bool face1 = (btn2 & 0x40u) != 0 || packet[49] >= 128u;
    bool face2 = (btn2 & 0x20u) != 0 || packet[50] >= 128u;
    bool face3 = (btn2 & 0x10u) != 0 || packet[51] >= 128u;

    bool r1 = (btn2 & 0x08u) != 0 || packet[52] >= 128u;
    bool l1 = (btn2 & 0x04u) != 0 || packet[53] >= 128u;

    if (opts->face_layout == FACE_LAYOUT_DS4) {
        state->keys[GP_KEY_X] = face0;
        state->keys[GP_KEY_A] = face1;
        state->keys[GP_KEY_B] = face2;
        state->keys[GP_KEY_Y] = face3;
    } else {
        state->keys[GP_KEY_Y] = face0;
        state->keys[GP_KEY_B] = face1;
        state->keys[GP_KEY_A] = face2;
        state->keys[GP_KEY_X] = face3;
    }

    state->keys[GP_KEY_L1] = l1;
    state->keys[GP_KEY_R1] = r1;
    state->keys[GP_KEY_SELECT] = (btn1 & 0x01u) != 0;
    state->keys[GP_KEY_L3] = (btn1 & 0x02u) != 0;
    state->keys[GP_KEY_R3] = (btn1 & 0x04u) != 0;
    state->keys[GP_KEY_START] = (btn1 & 0x08u) != 0;
    state->keys[GP_KEY_MODE] = packet[38] != 0;

    state->axes[GP_AXIS_LX] = stick_axis_value(packet[40], false);
    state->axes[GP_AXIS_LY] = stick_axis_value(packet[41], false);
    state->axes[GP_AXIS_RX] = stick_axis_value(packet[42], false);
    state->axes[GP_AXIS_RY] = stick_axis_value(packet[43], false);

    int32_t l2 = packet[55];
    int32_t r2 = packet[54];
    if ((btn2 & 0x01u) != 0 && l2 < 128) {
        l2 = 255;
    }
    if ((btn2 & 0x02u) != 0 && r2 < 128) {
        r2 = 255;
    }
    state->axes[GP_AXIS_L2] = l2;
    state->axes[GP_AXIS_R2] = r2;

    state->axes[GP_AXIS_HATX] = (dpad_right ? 1 : 0) - (dpad_left ? 1 : 0);
    state->axes[GP_AXIS_HATY] = (dpad_down ? 1 : 0) - (dpad_up ? 1 : 0);
}

static int32_t scale_motion_value(double scaled, int32_t min_value,
                                  int32_t max_value) {
    if (scaled <= (double)min_value) {
        return min_value;
    }
    if (scaled >= (double)max_value) {
        return max_value;
    }
    return (int32_t)llround(scaled);
}

static void handle_motion(struct bridge *b, const uint8_t *packet,
                          uint64_t now) {
    if (!b->motion_enabled) {
        return;
    }
    float ax = read_floatle(packet + 76);
    float ay = read_floatle(packet + 80);
    float az = read_floatle(packet + 84);
    float gp = read_floatle(packet + 88);
    float gy = read_floatle(packet + 92);
    float gr = read_floatle(packet + 96);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az) ||
        !isfinite(gp) || !isfinite(gy) || !isfinite(gr)) {
        if (now - b->last_motion_error_ms >= 1000u) {
            log_msg("[drop] non-finite motion value");
            b->last_motion_error_ms = now;
        }
        return;
    }

    if (b->opts.invert_accel_mask & (1u << 0)) {
        ax = -ax;
    }
    if (b->opts.invert_accel_mask & (1u << 1)) {
        ay = -ay;
    }
    if (b->opts.invert_accel_mask & (1u << 2)) {
        az = -az;
    }
    if (b->opts.invert_gyro_mask & (1u << 0)) {
        gp = -gp;
    }
    if (b->opts.invert_gyro_mask & (1u << 1)) {
        gy = -gy;
    }
    if (b->opts.invert_gyro_mask & (1u << 2)) {
        gr = -gr;
    }

    int32_t raw[MOTION_AXIS_COUNT];
    raw[MOTION_ACC_X] = scale_motion_value((double)ax * ACCEL_SCALE,
                                           ACCEL_MIN, ACCEL_MAX);
    raw[MOTION_ACC_Y] = scale_motion_value((double)ay * ACCEL_SCALE,
                                           ACCEL_MIN, ACCEL_MAX);
    raw[MOTION_ACC_Z] = scale_motion_value((double)az * ACCEL_SCALE,
                                           ACCEL_MIN, ACCEL_MAX);
    raw[MOTION_GYRO_X] = scale_motion_value((double)gp * GYRO_SCALE,
                                            GYRO_MIN, GYRO_MAX);
    raw[MOTION_GYRO_Y] = scale_motion_value((double)gy * GYRO_SCALE,
                                            GYRO_MIN, GYRO_MAX);
    raw[MOTION_GYRO_Z] = scale_motion_value((double)gr * GYRO_SCALE,
                                            GYRO_MIN, GYRO_MAX);
    motion_apply_raw(b, raw, now);
}

static void format_magic(const uint8_t *data, char out[5]) {
    for (int i = 0; i < 4; i++) {
        out[i] = (data[i] >= 32u && data[i] <= 126u) ? (char)data[i] : '.';
    }
    out[4] = '\0';
}

static void dump_datagram(struct bridge *b, const uint8_t *data, size_t len,
                          const struct sockaddr_in *from, uint64_t now) {
    if (!b->opts.dump && !b->opts.dump_all) {
        return;
    }
    uint64_t hash = fnv1a64(data, len);
    if (!b->opts.dump_all && b->have_last_dump && hash == b->last_dump_hash &&
        now - b->last_dump_ms < 1000u) {
        b->suppressed_dump_count++;
        return;
    }
    if (b->suppressed_dump_count > 0) {
        log_msg("[dump] suppressed %u identical datagram(s)",
                b->suppressed_dump_count);
        b->suppressed_dump_count = 0;
    }
    b->have_last_dump = true;
    b->last_dump_hash = hash;
    b->last_dump_ms = now;

    char from_ip[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, &from->sin_addr, from_ip, sizeof(from_ip)) == NULL) {
        strcpy(from_ip, "?");
    }
    unsigned int from_port = ntohs(from->sin_port);
    char magic[5];
    if (len >= 4u) {
        format_magic(data, magic);
    } else {
        strcpy(magic, "????");
    }
    long declared = len >= 8u ? (long)read_u16le(data + 6) : -1L;
    unsigned int version = len >= 6u ? read_u16le(data + 4) : 0u;
    uint32_t crc = len >= 12u ? read_u32le(data + 8) : 0u;
    uint32_t uid = len >= 16u ? read_u32le(data + 12) : 0u;
    uint32_t type = len >= 20u ? read_u32le(data + 16) : 0u;
    log_msg("[dump] from=%s:%u len=%zu declared=%ld magic=%s ver=%u "
            "crc=0x%08x uid=0x%08x type=0x%08x",
            from_ip, from_port, len, declared, magic, version, crc, uid, type);

    if (len < 20u) {
        size_t show = len < 40u ? len : 40u;
        char raw[81];
        size_t pos = 0;
        for (size_t i = 0; i < show; i++) {
            pos += (size_t)snprintf(raw + pos, sizeof(raw) - pos, "%02x",
                                    data[i]);
        }
        raw[pos] = '\0';
        log_msg("[dump] short raw=%s", raw);
        return;
    }

    if (type == DSU_MSG_PAD_DATA && len >= DSU_PAD_PACKET_SIZE) {
        log_msg("[dump] pad=%u state=%u model=%u conn=%u active=%u seq=%u "
                "battery=%u mac=%02x:%02x:%02x:%02x:%02x:%02x home=%u touch=%u",
                data[20], data[21], data[22], data[23], data[31],
                read_u32le(data + 32), data[30], data[24], data[25], data[26],
                data[27], data[28], data[29], data[38], data[39]);
        log_msg("[dump] buttons=0x%02x,0x%02x sticks=(%u,%u,%u,%u)",
                data[36], data[37], data[40], data[41], data[42], data[43]);
        log_msg("[dump] analog dpad=(%u,%u,%u,%u) face=(%u,%u,%u,%u) "
                "shoulders r1=%u l1=%u r2=%u l2=%u",
                data[44], data[45], data[46], data[47],
                data[48], data[49], data[50], data[51],
                data[52], data[53], data[54], data[55]);
        log_msg("[dump] touch1=(%u,%u,%u,%u) touch2=(%u,%u,%u,%u) "
                "motion_ts=%llu",
                data[56], data[57], read_u16le(data + 58), read_u16le(data + 60),
                data[62], data[63], read_u16le(data + 64), read_u16le(data + 66),
                (unsigned long long)read_u64le(data + 68));
        log_msg("[dump] accel_g=(%.6f,%.6f,%.6f) gyro_dps=(%.6f,%.6f,%.6f)",
                read_floatle(data + 76), read_floatle(data + 80),
                read_floatle(data + 84), read_floatle(data + 88),
                read_floatle(data + 92), read_floatle(data + 96));
    }
}

static bool validate_packet(const uint8_t *data, size_t *len_inout,
                            uint32_t *type_out, uint16_t *declared_out) {
    size_t len = *len_inout;
    if (len < DSU_MIN_PACKET_SIZE) {
        log_msg("[drop] truncated header (%zu bytes)", len);
        return false;
    }
    if (memcmp(data, "DSUS", 4) != 0 && memcmp(data, "DSUC", 4) != 0) {
        char magic[5];
        format_magic(data, magic);
        log_msg("[drop] bad magic '%s'", magic);
        return false;
    }
    uint16_t version = read_u16le(data + 4);
    if (version > DSU_PROTOCOL_VERSION) {
        log_msg("[drop] unsupported protocol version %u", version);
        return false;
    }
    uint16_t declared = read_u16le(data + 6);
    if (declared < 4u) {
        log_msg("[drop] declared length too small (%u)", declared);
        return false;
    }
    size_t expected = DSU_HEADER_SIZE + (size_t)declared;
    if (len < expected) {
        log_msg("[drop] truncated datagram received=%zu declared=%u expected=%zu",
                len, declared, expected);
        return false;
    }
    if (len > expected) {
        len = expected;
    }
    uint32_t packet_crc = read_u32le(data + 8);
    uint32_t computed_crc = dsu_crc32(data, len);
    if (packet_crc != computed_crc) {
        log_msg("[drop] bad crc got=0x%08x expected=0x%08x",
                packet_crc, computed_crc);
        return false;
    }
    *len_inout = len;
    *declared_out = declared;
    *type_out = read_u32le(data + 16);
    return true;
}

static void handle_pad_data(struct bridge *b, const uint8_t *packet,
                            uint64_t now) {
    uint8_t slot = packet[20];
    uint8_t expected_slot = b->opts.slot;
    if (b->opts.slot_auto) {
        if (!b->slot_locked) {
            b->slot_locked = true;
            b->active_slot = slot;
            log_msg("[pad] auto-selected slot=%u", slot);
        }
        expected_slot = b->active_slot;
    }
    if (slot != expected_slot) {
        if (now - b->last_slot_warn_ms >= 1000u) {
            if (b->suppressed_slot_warnings > 0) {
                log_msg("[drop] slot mismatch got=%u expected=%u "
                        "(suppressed %u)",
                        slot, expected_slot, b->suppressed_slot_warnings);
                b->suppressed_slot_warnings = 0;
            } else {
                log_msg("[drop] slot mismatch got=%u expected=%u", slot,
                        expected_slot);
            }
            b->last_slot_warn_ms = now;
        } else {
            b->suppressed_slot_warnings++;
        }
        return;
    }

    bool pad_connected = packet[21] == 2u && packet[31] != 0;
    if (!pad_connected) {
        release_gamepad(b, now, "disconnected");
        handle_motion(b, packet, now);
        return;
    }

    if (!b->pad_active) {
        b->pad_active = true;
        log_msg("[pad] connected slot=%u seq=%u model=%u conn=%u battery=%u",
                slot, read_u32le(packet + 32), packet[22], packet[23],
                packet[30]);
    }
    b->last_pad_seen_ms = now;
    struct gamepad_state next_state;
    build_gamepad_state(&b->opts, packet, &next_state);
    gamepad_apply(b, &next_state);
    handle_motion(b, packet, now);
}

static void process_packet(struct bridge *b, const uint8_t *data, size_t len,
                           uint64_t now) {
    uint32_t type = 0;
    uint16_t declared = 0;
    if (!validate_packet(data, &len, &type, &declared)) {
        return;
    }
    switch (type) {
        case DSU_MSG_VERSION:
        case DSU_MSG_LIST_PORTS:
        case DSU_MSG_RUMBLE_INFO:
        case DSU_MSG_RUMBLE_SET:
            return;
        case DSU_MSG_PAD_DATA:
            if (declared != DSU_PAD_DECLARED_LEN ||
                len != DSU_PAD_PACKET_SIZE) {
                log_msg("[drop] controller data declared=%u total=%zu "
                        "(expected declared=%u total=%u)",
                        declared, len, DSU_PAD_DECLARED_LEN,
                        DSU_PAD_PACKET_SIZE);
                return;
            }
            handle_pad_data(b, data, now);
            return;
        default:
            log_msg("[drop] unsupported message type 0x%08x", type);
            return;
    }
}

static void init_request_packet(uint8_t *buf, size_t total_len,
                                uint16_t declared_len, uint32_t type,
                                uint32_t uid) {
    memset(buf, 0, total_len);
    memcpy(buf, "DSUC", 4);
    write_u16le(buf + 4, DSU_PROTOCOL_VERSION);
    write_u16le(buf + 6, declared_len);
    write_u32le(buf + 8, 0);
    write_u32le(buf + 12, uid);
    write_u32le(buf + 16, type);
}

static void finish_request_packet(uint8_t *buf, size_t total_len) {
    write_u32le(buf + 8, 0);
    write_u32le(buf + 8, dsu_crc32(buf, total_len));
}

static uint64_t send_request_packet(struct bridge *b, const uint8_t *buf,
                                    size_t len) {
    if (sendto(b->udp_fd, buf, len, 0,
               (const struct sockaddr *)&b->opts.target_addr,
               sizeof(b->opts.target_addr)) == (ssize_t)len) {
        return 0;
    }
    return (uint64_t)(uint32_t)errno;
}

static void send_active_requests(struct bridge *b, uint64_t now) {
    if (!b->opts.has_target) {
        return;
    }
    uint8_t buf[REQUEST_LIST_PORTS_SIZE];
    uint64_t send_err = 0;

    init_request_packet(buf, REQUEST_VERSION_SIZE, 4u, DSU_MSG_VERSION,
                        b->source_uid);
    finish_request_packet(buf, REQUEST_VERSION_SIZE);
    uint64_t err = send_request_packet(b, buf, REQUEST_VERSION_SIZE);
    if (err != 0) {
        send_err = err;
    }

    init_request_packet(buf, REQUEST_LIST_PORTS_SIZE, REQUEST_DECLARED_LEN,
                        DSU_MSG_LIST_PORTS, b->source_uid);
    write_u32le(buf + 20, 4u);
    buf[24] = 0;
    buf[25] = 1;
    buf[26] = 2;
    buf[27] = 3;
    finish_request_packet(buf, REQUEST_LIST_PORTS_SIZE);
    err = send_request_packet(b, buf, REQUEST_LIST_PORTS_SIZE);
    if (err != 0) {
        send_err = err;
    }

    init_request_packet(buf, REQUEST_PAD_DATA_SIZE, REQUEST_DECLARED_LEN,
                        DSU_MSG_PAD_DATA, b->source_uid);
    buf[20] = 1u;
    buf[21] = b->opts.slot;
    finish_request_packet(buf, REQUEST_PAD_DATA_SIZE);
    err = send_request_packet(b, buf, REQUEST_PAD_DATA_SIZE);
    if (err != 0) {
        send_err = err;
    }

    if (send_err != 0 &&
        (b->last_send_error_ms == 0 ||
         now - b->last_send_error_ms >= REQUEST_INTERVAL_MS)) {
        log_msg("[net] sendto failed: %s", strerror((int)send_err));
        b->last_send_error_ms = now;
    }
}

static int create_udp_socket(uint16_t port) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        int err = errno;
        log_msg("[error] socket(AF_INET, SOCK_DGRAM) failed: %s",
                strerror(err));
        return -1;
    }
    int one = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0) {
        int err = errno;
        log_msg("[warn] SO_REUSEADDR failed: %s", strerror(err));
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        int err = errno;
        log_msg("[error] bind(0.0.0.0:%u) failed: %s", port, strerror(err));
        close(fd);
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    return fd;
}

static void destroy_device(int fd) {
    if (fd >= 0) {
        if (ioctl(fd, UI_DEV_DESTROY, 0UL) < 0) {
            int err = errno;
            log_msg("[uinput] UI_DEV_DESTROY failed: %s", strerror(err));
        }
        close(fd);
    }
}

static void cleanup_bridge(struct bridge *b) {
    if (b->gamepad_fd >= 0) {
        gamepad_emit_full_neutral(b);
    }
    if (b->motion_fd >= 0) {
        motion_emit_full_neutral(b);
    }
    destroy_device(b->gamepad_fd);
    destroy_device(b->motion_fd);
    b->gamepad_fd = -1;
    b->motion_fd = -1;
    if (b->udp_fd >= 0) {
        close(b->udp_fd);
        b->udp_fd = -1;
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    struct bridge b;
    memset(&b, 0, sizeof(b));
    b.udp_fd = -1;
    b.gamepad_fd = -1;
    b.motion_fd = -1;

    int parse_result = parse_args(argc, argv, &b.opts);
    if (parse_result == 1) {
        return 0;
    }
    if (parse_result != 0) {
        return 2;
    }
    install_signal_handlers();
    b.source_uid = random_u32();

    b.udp_fd = create_udp_socket(b.opts.listen_port);
    if (b.udp_fd < 0) {
        return 1;
    }
    log_msg("[net] listening on 0.0.0.0:%u (%s mode)", b.opts.listen_port,
            b.opts.has_target ? "active" : "passive");

    if (!b.opts.dry_run) {
        b.gamepad_fd = create_gamepad_device();
        if (b.gamepad_fd < 0) {
            cleanup_bridge(&b);
            return 1;
        }
        if (!b.opts.no_motion) {
            b.motion_fd = create_motion_device();
            if (b.motion_fd < 0) {
                log_msg("[warn] motion sensor unavailable; continuing with "
                        "gamepad only");
                b.motion_enabled = false;
            } else {
                b.motion_enabled = true;
            }
        }
        sleep_ms(CREATE_SETTLE_MS);
        gamepad_emit_full_neutral(&b);
        if (b.motion_enabled) {
            motion_emit_full_neutral(&b);
        }
    } else {
        b.motion_enabled = !b.opts.no_motion;
        log_msg("[dry-run] uinput disabled");
    }

    if (b.opts.has_target) {
        char ip[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &b.opts.target_addr.sin_addr, ip,
                      sizeof(ip)) == NULL) {
            strcpy(ip, "?");
        }
        log_msg("[net] active polling %s:%u every %u ms", ip,
                b.opts.target_port, REQUEST_INTERVAL_MS);
    }
    if (b.opts.slot_auto) {
        log_msg("[bridge] ready (slot=auto timeout=%dms layout=%s motion=%s "
                "uid=0x%08x)",
                b.opts.timeout_ms,
                b.opts.face_layout == FACE_LAYOUT_DS4 ? "ds4" : "canonical",
                b.motion_enabled ? "on" : "off", b.source_uid);
    } else {
        log_msg("[bridge] ready (slot=%u timeout=%dms layout=%s motion=%s "
                "uid=0x%08x)",
                b.opts.slot, b.opts.timeout_ms,
                b.opts.face_layout == FACE_LAYOUT_DS4 ? "ds4" : "canonical",
                b.motion_enabled ? "on" : "off", b.source_uid);
    }

    b.next_request_ms = 0;
    while (!g_stop) {
        uint64_t now = monotonic_ms();
        if (b.opts.has_target && now >= b.next_request_ms) {
            send_active_requests(&b, now);
            b.next_request_ms = now + REQUEST_INTERVAL_MS;
        }
        if (b.pad_active && b.opts.timeout_ms > 0 &&
            now - b.last_pad_seen_ms > (uint64_t)b.opts.timeout_ms) {
            release_gamepad(&b, now, "timeout");
        }

        struct pollfd pfd;
        pfd.fd = b.udp_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int poll_result = poll(&pfd, 1, 100);
        if (poll_result < 0) {
            if (errno == EINTR) {
                continue;
            }
            int err = errno;
            log_msg("[net] poll failed: %s", strerror(err));
            sleep_ms(100);
            continue;
        }
        if (poll_result == 0) {
            continue;
        }
        if (!(pfd.revents & POLLIN)) {
            continue;
        }

        for (;;) {
            uint8_t packet[2048];
            struct sockaddr_in from;
            socklen_t from_len = sizeof(from);
            memset(&from, 0, sizeof(from));
            ssize_t n = recvfrom(b.udp_fd, packet, sizeof(packet), 0,
                                 (struct sockaddr *)&from, &from_len);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                }
                int err = errno;
                log_msg("[net] recvfrom failed: %s", strerror(err));
                break;
            }
            now = monotonic_ms();
            dump_datagram(&b, packet, (size_t)n, &from, now);
            process_packet(&b, packet, (size_t)n, now);
            if (g_stop) {
                break;
            }
        }
    }

    log_msg("[bridge] shutting down");
    cleanup_bridge(&b);
    return 0;
}
