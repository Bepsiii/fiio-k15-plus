// k15-spotctl: lightweight helper for Spotify Connect on FiiO K15
// Subcommands:
//   mq <msg>                    Send ASCII message to /player POSIX mqueue
//   send <sock> <cmd>           Send Unix datagram command to librespot control socket
//   ir-dump [dev]               Print IR remote events from /dev/input/event0
//   ir-daemon <sock> <state> [dev] [play_hex] [next_hex] [prev_hex]
//                               Forward IR remote Play/Pause, Next, Prev to librespot
//                               when Spotify Connect is active (state=playing|paused).

#define _GNU_SOURCE
#include "k15_version.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <mqueue.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int cmd_mq(const char *queue, const char *msg) {
    mqd_t mq = mq_open(queue, O_WRONLY | O_NONBLOCK);
    if (mq == (mqd_t)-1) {
        perror("mq_open");
        return 1;
    }
    if (mq_send(mq, msg, strlen(msg), 0) != 0) {
        perror("mq_send");
        mq_close(mq);
        return 1;
    }
    mq_close(mq);
    return 0;
}

static int send_dgram(const char *sock_path, const char *payload) {
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);
    ssize_t n = sendto(fd, payload, strlen(payload), 0,
                       (struct sockaddr *)&addr, sizeof(addr));
    int saved = errno;
    close(fd);
    if (n < 0) {
        errno = saved;
        perror("sendto");
        return 1;
    }
    return 0;
}

static int spotify_active(const char *state_path) {
    FILE *f = fopen(state_path, "r");
    if (!f) return 0;
    char line[128];
    int active = 0;
    if (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "state=playing", 13) == 0 ||
            strncmp(line, "state=paused", 12) == 0) {
            active = 1;
        }
    }
    fclose(f);
    return active;
}

static int cmd_ir_dump(const char *dev) {
    int fd = open(dev, O_RDONLY);
    if (fd < 0) {
        perror("open input");
        return 1;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("Listening on %s (press remote buttons)...\n", dev);
    struct input_event ev;
    while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_MSC && ev.code == MSC_SCAN) {
            printf("MSC_SCAN 0x%04x (%u)\n", (unsigned)ev.value, (unsigned)ev.value);
        } else if (ev.type == EV_KEY && ev.value == 1) {
            printf("KEY code=%u\n", (unsigned)ev.code);
        }
    }
    close(fd);
    return 0;
}

static int cmd_ir_daemon(const char *sock_path, const char *state_path,
                         const char *dev, uint32_t code_play,
                         uint32_t code_next, uint32_t code_prev) {
    int fd = open(dev, O_RDONLY);
    if (fd < 0) {
        perror("open input");
        return 1;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("ir-daemon listening on %s (play=0x%x next=0x%x prev=0x%x)\n",
           dev, code_play, code_next, code_prev);

    struct input_event ev;
    uint32_t last_code = 0;
    uint64_t last_ms = 0;

    while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type != EV_MSC || ev.code != MSC_SCAN) continue;
        uint32_t sc = (uint32_t)ev.value;
        const char *action = NULL;
        if (sc == code_play) action = "p";
        else if (sc == code_next) action = "n";
        else if (sc == code_prev) action = "b";
        if (!action) continue;

        uint64_t now = mono_ms();
        if (sc == last_code && (now - last_ms) < 350) {
            last_ms = now; // absorb NEC repeat frames while button held
            continue;
        }
        last_code = sc;
        last_ms = now;

        if (spotify_active(state_path)) {
            printf("IR 0x%04x -> spotify '%s'\n", sc, action);
            send_dgram(sock_path, action);
        }
    }
    close(fd);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-V"))) {
        printf("k15-spotctl %s\n", K15_PLUS_VERSION);
        return 0;
    }
    if (argc < 2) {
        fprintf(stderr, "usage: %s mq|send|ir-dump|ir-daemon ...\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "mq") == 0) {
        if (argc == 3) return cmd_mq("/player", argv[2]);
        if (argc == 4) return cmd_mq(argv[2], argv[3]);
        return 2;
    }
    if (strcmp(argv[1], "send") == 0 && argc == 4) {
        return send_dgram(argv[2], argv[3]);
    }
    if (strcmp(argv[1], "ir-dump") == 0) {
        return cmd_ir_dump(argc >= 3 ? argv[2] : "/dev/input/event0");
    }
    if (strcmp(argv[1], "ir-daemon") == 0 && argc >= 7) {
        const char *sock = argv[2];
        const char *state = argv[3];
        const char *dev = argv[4];
        uint32_t c_play = (uint32_t)strtoul(argv[5], NULL, 0);
        uint32_t c_next = (uint32_t)strtoul(argv[6], NULL, 0);
        uint32_t c_prev = (uint32_t)strtoul(argv[7], NULL, 0);
        return cmd_ir_daemon(sock, state, dev, c_play, c_next, c_prev);
    }
    fprintf(stderr, "invalid arguments\n");
    return 2;
}
