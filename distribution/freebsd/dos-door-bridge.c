#include <libdosbox/libdosbox.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct bridge {
    uint32_t tick_ms;
    uint32_t last_io_ms;
    uint8_t input[4096];
    size_t offset;
    size_t pending;
    unsigned received;
    unsigned sent;
    int closed;
    unsigned columns;
    unsigned rows;
    char screen[80 * 25];
};

static volatile sig_atomic_t interrupted;

static void interrupt(int signal_number)
{
    (void)signal_number;
    interrupted = 1;
}

static void fill(struct bridge *bridge)
{
    if (bridge->closed || bridge->pending == sizeof(bridge->input))
        return;
    if (bridge->offset + bridge->pending == sizeof(bridge->input)) {
        memmove(bridge->input, bridge->input + bridge->offset, bridge->pending);
        bridge->offset = 0;
    }
    const size_t end = bridge->offset + bridge->pending;
    const ssize_t count = read(STDIN_FILENO, bridge->input + end, sizeof(bridge->input) - end);
    if (count > 0) {
        bridge->pending += (size_t)count;
        bridge->last_io_ms = bridge->tick_ms;
    } else if (count == 0 || (errno != EAGAIN && errno != EINTR))
        bridge->closed = 1;
}

static int carrier(void *context)
{
    struct bridge *bridge = context;
    fill(bridge);
    return !interrupted && !bridge->closed;
}

static int stop(void *context)
{
    return !carrier(context);
}

static int peek(void *context, uint32_t offset, uint8_t *byte)
{
    struct bridge *bridge = context;
    fill(bridge);
    if (offset >= bridge->pending)
        return 0;
    *byte = bridge->input[bridge->offset + offset];
    return 1;
}

static void consume(void *context)
{
    struct bridge *bridge = context;
    if (bridge->pending) {
        bridge->offset++;
        bridge->pending--;
        bridge->received++;
        if (!bridge->pending)
            bridge->offset = 0;
    }
}

static int send_byte(void *context, uint8_t byte)
{
    struct bridge *bridge = context;
    const ssize_t count = write(STDOUT_FILENO, &byte, 1);
    if (count == 1) {
        bridge->sent++;
        bridge->last_io_ms = bridge->tick_ms;
        return 1;
    }
    if (count < 0 && errno != EAGAIN && errno != EINTR)
        bridge->closed = 1;
    return 0;
}

static uint32_t ticks(void *context)
{
    struct bridge *bridge = context;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC_FAST, &now) != 0)
        return 0;
    bridge->tick_ms = (uint32_t)((uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000);
    return bridge->tick_ms;
}

static void idle(void *context, uint32_t milliseconds)
{
    struct bridge *bridge = context;
    if (!milliseconds) {
        sched_yield();
    } else {
        struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };
        if (bridge->pending == sizeof(bridge->input))
            input.fd = -1;
        int timeout = milliseconds > 25 ? 25 : (int)milliseconds;
        /* Keep normal pacing around serial I/O. A readable pipe ends this wait early. */
        if (timeout == 1 && (bridge->sent || bridge->received) && !bridge->pending &&
            !bridge->closed && !interrupted && bridge->tick_ms - bridge->last_io_ms >= 200u)
            timeout = 4;
        (void)poll(&input, 1, timeout);
        fill(bridge);
    }
}

static void screen_changed(void *context, uint16_t columns, uint16_t rows,
                           uint16_t code_page, const libdosbox_text_cell *cells)
{
    (void)code_page;
    struct bridge *bridge = context;
    if (!cells || !columns || !rows || columns > 80 || rows > 25)
        return;
    bridge->columns = columns;
    bridge->rows = rows;
    for (size_t i = 0; i < (size_t)columns * rows; ++i) {
        const uint8_t character = cells[i].character;
        bridge->screen[i] = character >= 32 && character <= 126 ? (char)character : ' ';
    }
}

static int nonblocking(int fd)
{
    const int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

int main(int argc, char **argv)
{
    if (argc != 5 || argv[1][0] != '/' || argv[2][0] != '/' ||
        argv[3][0] != '/' || argv[4][0] != '/')
        return 2;
    if (!nonblocking(STDIN_FILENO) || !nonblocking(STDOUT_FILENO))
        return 2;
    struct sigaction action = { .sa_handler = interrupt };
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, NULL) != 0 ||
        sigaction(SIGINT, &action, NULL) != 0 || signal(SIGPIPE, SIG_IGN) == SIG_ERR)
        return 2;

    struct bridge bridge = {0};
    const libdosbox_drive drives[] = {
        { .path = argv[1], .flags = LIBDOSBOX_DRIVE_READ_ONLY, .letter = 'C' },
        { .path = argv[2], .letter = 'D' },
        { .path = argv[3], .flags = LIBDOSBOX_DRIVE_READ_ONLY, .letter = 'E' },
        { .path = argv[4], .flags = LIBDOSBOX_DRIVE_READ_ONLY, .letter = 'F' }
    };
    const libdosbox_clock clock = { &bridge, ticks, idle };
    const libdosbox_serial serial = { &bridge, 38400, carrier, peek, consume, send_byte };
    const libdosbox_text text = { .context = &bridge, .screen_changed = screen_changed };
    const libdosbox_launch launch = {
        .drives = drives,
        .drive_count = sizeof(drives) / sizeof(*drives),
        .program = "C:\\SFXRUN.BAT",
        .clock = &clock,
        .serial = &serial,
        .text = &text,
        .stop_requested = stop,
        .context = &bridge
    };
    libdosbox_result result = {0};
    const libdosbox_api_v2 *api = libdosbox_get_api(LIBDOSBOX_ABI_V2);
    if (!api)
        return 2;
    const libdosbox_status status = api->run(&launch, &result);
    fprintf(stderr, "libDOSBox %s status=%u exit=%u dos=%u rx=%u tx=%u carrier=%d\n",
            api->source_release, status, result.exit_code, result.dos_error,
            bridge.received, bridge.sent, !bridge.closed && !interrupted);
    if (status != LIBDOSBOX_OK || result.exit_code || !bridge.sent) {
        for (unsigned row = 0; row < bridge.rows; ++row)
            fprintf(stderr, "%.*s\n", (int)bridge.columns, bridge.screen + row * bridge.columns);
    }
    if (status == LIBDOSBOX_STOPPED && (bridge.closed || interrupted))
        return 0;
    return status == LIBDOSBOX_OK ? (int)(result.exit_code & 255) : 1;
}
