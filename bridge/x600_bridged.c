/*
 * x600_bridged — static, dependency-free X600 -> Home Assistant MQTT bridge.
 *
 * Runs ON the robot next to the stock tyclient (Tuya app keeps working).
 * Mirrors tyclient's role: reads robot state from local sources and publishes
 * it over MQTT; accepts commands over MQTT and forwards them to bvrobot.
 *
 * Zero external deps: a minimal MQTT 3.1.1 client (QoS 0) is embedded below,
 * so the binary is fully static and runs on any musl/glibc ARM board.
 *
 * Confirmed firmware facts (see ../README.md):
 *   - bvrobot map/trajectory server: TCP 127.0.0.1:1234, send "map" -> reply.
 *   - state file:  /state.pbstream
 *   - tyclient DP log: /mnt/UDISK/bvlog/TYsdk.log
 *   - control cmds: BASE_ENUM::dev_ctr_cmd_enum (framing confirmed via probe.sh)
 *
 * Build (static):  make arm      -> build/x600_bridged.arm
 * Build (native):  make native   -> build/x600_bridged   (for testing)
 *
 * Usage:
 *   x600_bridged --host <broker> [--port 1883] [--user U] [--pass P]
 *                [--state-interval 5] [--probe]
 */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------- config ---- */
#define MAP_PORT        1234   /* not always listening; map also via Tuya DP kRequestMapTrj */
#define STATE_FILE      "/mnt/UDISK/data/state.pbstream"
#define BVLOG           "/mnt/UDISK/bvlog/bvrobot.log"  /* kBV_RobotState JSON lives here */
#define TYCLIENT_LOG    "/mnt/UDISK/bvlog/TYsdk.log"
#define CMD_HELPER      "/usr/ty/x600_cmd"
/* MsgQ ids + mtype enum ints captured live via strace (2026-12-31):
 *   BvReadMsgQ blocks on msgrcv(0, ...) — queue id 0 is the command/state
 *   queue; mtype 2=kBV_RobotState, 4=setting/volume, 16=command (JSON
 *   {"Cmd":...}). 32769 was wrong (nothing reads it). */
#define MQ_CMD          0   /* BvReadMsgQ blocks on msgrcv(0,...) per strace */
#define MT_CMD          16
#define NODE_ID         "x600"
#define BASE_TOPIC      "x600_bridge/x600"
#define DISC_PREFIX     "homeassistant"
#define MAX_PAYLOAD     8192
#define MAX_TOPIC       256

typedef struct {
    const char *host;
    int         port;
    const char *user;
    const char *pass;
    int         state_interval;   /* seconds */
    int         probe;
} config_t;

/* ------------------------------------------------------------- utils ----- */
static void loge(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "[x600d] "); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
    va_end(ap);
}
static long now_s(void) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); return ts.tv_sec;
}
static void sleep_s(double s) {
    struct timespec ts; ts.tv_sec = (time_t)s;
    ts.tv_nsec = (long)((s - ts.tv_sec) * 1e9); nanosleep(&ts, NULL);
}

/* --------------------------------------------------- minimal MQTT client -- */
/* MQTT 3.1.1, QoS 0 only. Packet types: */
#define MQTT_CONNECT    0x10
#define MQTT_CONNACK    0x20
#define MQTT_PUBLISH    0x30
#define MQTT_SUBSCRIBE  0x80
#define MQTT_SUBACK     0x90
#define MQTT_PINGREQ    0xC0
#define MQTT_PINGRESP   0xD0
#define MQTT_DISCONNECT 0xE0

typedef struct {
    int         fd;
    char        client_id[64];
    int         keepalive;
    long        last_ping;
    int         connected;
} mqtt_t;

static int enc_len(unsigned char *b, uint32_t len) {
    int i = 0;
    do { unsigned char c = len % 128; len /= 128; if (len) c |= 0x80; b[i++] = c; }
    while (len);
    return i;
}
static int put_str(unsigned char *b, const char *s) {
    uint16_t n = (uint16_t)strlen(s);
    b[0] = n >> 8; b[1] = n & 0xFF;
    memcpy(b + 2, s, n);
    return 2 + n;
}

static int mqtt_connect(mqtt_t *m, const char *host, int port,
                        const char *user, const char *pass) {
    if (m->fd >= 0) close(m->fd);   /* reconnect: drop old socket, don't leak fd */
    m->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (m->fd < 0) return -1;
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET; sa.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        struct hostent *he = gethostbyname(host);
        if (!he) { close(m->fd); return -1; }
        memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
    }
    if (connect(m->fd, (struct sockaddr *)&sa, sizeof sa) < 0) { close(m->fd); m->fd = -1; return -1; }
    int one = 1; setsockopt(m->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    /* build CONNECT: [type][rl][variable header][payload] */
    unsigned char buf[512];
    buf[0] = MQTT_CONNECT;
    unsigned char rl[4];
    int rln = enc_len(rl, 0);          /* placeholder remaining-length field */
    int vl  = 1 + rln;                 /* offset of variable header */
    int o   = vl;
    o += put_str(buf + o, "MQTT");     /* protocol name */
    buf[o++] = 0x04;                   /* protocol level 3.1.1 */
    buf[o++] = 0x02 | (user ? 0x80 : 0) | (pass ? 0x40 : 0); /* clean+user+pass */
    buf[o++] = m->keepalive >> 8; buf[o++] = m->keepalive & 0xFF;
    o += put_str(buf + o, m->client_id);
    if (user) o += put_str(buf + o, user);
    if (pass) o += put_str(buf + o, pass);
    /* remaining length = bytes after the rl field; re-encode in place */
    int remlen = o - vl;
    unsigned char tmp[4]; int tn = enc_len(tmp, (uint32_t)remlen);
    memmove(buf + 1 + tn, buf + 1 + rln, remlen);
    memcpy(buf + 1, tmp, tn);
    o += (tn - rln);
    if (write(m->fd, buf, o) != o) { close(m->fd); m->fd = -1; return -1; }

    /* read CONNACK */
    unsigned char h[4];
    if (read(m->fd, h, 2) != 2) { close(m->fd); m->fd = -1; return -1; }
    if ((h[0] & 0xF0) != MQTT_CONNACK) { close(m->fd); m->fd = -1; return -1; }
    m->connected = 1; m->last_ping = now_s();
    loge("mqtt connected to %s:%d", host, port);
    return 0;
}

static int mqtt_publish(mqtt_t *m, const char *topic, const char *payload, int retain) {
    if (m->fd < 0 || !m->connected) return -1;
    int plen = (int)strlen(payload);
    unsigned char *buf = malloc((size_t)plen + MAX_TOPIC + 16);   /* map hex is ~100 KB */
    if (!buf) return -1;
    int o = 0;
    buf[o++] = MQTT_PUBLISH | (retain ? 0x01 : 0);
    unsigned char rl[4]; int rln = enc_len(rl, 0); o += rln; int hlen = o;
    o += put_str(buf + o, topic);
    memcpy(buf + o, payload, plen); o += plen;
    int remlen = o - hlen;
    unsigned char tmp[4]; int tn = enc_len(tmp, (uint32_t)remlen);
    memmove(buf + 1 + tn, buf + 1 + rln, remlen + 0);
    memcpy(buf + 1, tmp, tn);
    o += (tn - rln);
    int rc = write(m->fd, buf, o) == o ? 0 : -1;
    free(buf);
    return rc;
}

static int mqtt_subscribe(mqtt_t *m, const char *topic) {
    if (m->fd < 0) return -1;
    unsigned char buf[MAX_TOPIC + 8]; int o = 0;
    buf[o++] = MQTT_SUBSCRIBE | 0x02;
    unsigned char rl[4]; int rln = enc_len(rl, 0); o += rln; int hlen = o;
    buf[o++] = 0x00; buf[o++] = 0x01;             /* packet id */
    o += put_str(buf + o, topic);
    buf[o++] = 0x00;                              /* QoS 0 */
    int remlen = o - hlen;
    unsigned char tmp[4]; int tn = enc_len(tmp, (uint32_t)remlen);
    memmove(buf + 1 + tn, buf + 1 + rln, remlen);
    memcpy(buf + 1, tmp, tn); o += (tn - rln);
    return (write(m->fd, buf, o) == o) ? 0 : -1;
}

/* Read one packet; returns type byte or -1. Fills topic/payload for PUBLISH. */
static int mqtt_read(mqtt_t *m, char *topic, int *topiclen, char *payload, int *paylen) {
    unsigned char h[1];
    ssize_t r = read(m->fd, h, 1);
    if (r == 0) loge("mqtt eof from broker");
    else if (r < 0) loge("mqtt read err");
    if (r <= 0) { m->connected = 0; return -1; }
    uint32_t rem = 0, mul = 1;
    for (int ri = 0; ri < 4; ri++) {
        unsigned char b; if (read(m->fd, &b, 1) != 1) { loge("mqtt hdr short"); return -1; }
        rem += (b & 0x7F) * mul; mul *= 128;
        if (!(b & 0x80)) break;
    }
    loge("mqtt pkt type %02x rem %u", h[0], rem);
    unsigned char *body = malloc(rem + 1);
    if (!body) return -1;
    uint32_t got = 0;
    while (got < rem) {
        r = read(m->fd, body + got, rem - got);
        if (r <= 0) { free(body); m->connected = 0;
            loge("mqtt body short got %u rem %u hdr %02x r %zd", got, rem, h[0], r); return -1; }
        got += r;
    }
    int type = h[0] & 0xF0;
    if (type == MQTT_PUBLISH && topic && payload) {
        int tl = (body[0] << 8) | body[1];
        if (tl > MAX_TOPIC - 1) tl = MAX_TOPIC - 1;
        memcpy(topic, body + 2, tl); topic[tl] = 0;
        if (topiclen) *topiclen = tl;
        int pl = (int)rem - 2 - tl;
        if (pl > MAX_PAYLOAD - 1) pl = MAX_PAYLOAD - 1;
        memcpy(payload, body + 2 + tl, pl); payload[pl] = 0;
        if (paylen) *paylen = pl;
    }
    free(body);
    return type;
}

/* ------------------------------------------------------- bvrobot backend -- */
/* TCP connect with a bounded timeout (a filtered port would otherwise stall
 * through SYN retries for ~2 min). Returns fd or -1. */
static int tcp_connect(const char *ip, int port, int timeout_s) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET; sa.sin_port = htons(port);
    inet_pton(AF_INET, ip, &sa.sin_addr);
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int r = connect(fd, (struct sockaddr *)&sa, sizeof sa);
    if (r < 0 && errno == EINPROGRESS) {
        fd_set wf; FD_ZERO(&wf); FD_SET(fd, &wf);
        struct timeval tv = {timeout_s, 0};
        r = select(fd + 1, NULL, &wf, NULL, &tv);
        if (r <= 0) { close(fd); return -1; }
        int err = 0; socklen_t el = sizeof err;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
        if (err) { close(fd); return -1; }
    } else if (r < 0) { close(fd); return -1; }
    fcntl(fd, F_SETFL, flags);   /* back to blocking */
    return fd;
}

static int bv_read_map(char *out, int outcap, int timeout_s) {
    int fd = tcp_connect("127.0.0.1", MAP_PORT, timeout_s);
    if (fd < 0) return -1;
    struct timeval tv = {timeout_s, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (write(fd, "map", 3) != 3) { close(fd); return -1; }
    int total = 0; ssize_t r;
    while (total < outcap - 1 && (r = read(fd, out + total, outcap - 1 - total)) > 0)
        total += r;
    close(fd);
    out[total] = 0;
    return total;
}

#define MAP_FILE  "/mnt/UDISK/map/map.tar.gz"

/* Local map store (gzipped sweeper.MapData); the 1234 server is not always up. */
static int read_map_file(char *out, int outcap) {
    FILE *f = fopen(MAP_FILE, "rb");
    if (!f) return -1;
    int n = (int)fread(out, 1, outcap, f);
    fclose(f);
    return n > 0 ? n : -1;
}

static int to_hex(const char *in, int n, char *out) {
    static const char H[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) { out[2 * i] = H[(unsigned char)in[i] >> 4]; out[2 * i + 1] = H[in[i] & 15]; }
    out[2 * n] = 0;
    return 2 * n;
}

/* tail tyclient log; returns lines appended to out (newline separated). */
static int bv_tail_log(long *off, char *out, int outcap) {
    FILE *f = fopen(TYCLIENT_LOG, "r");
    if (!f) return 0;
    fseek(f, *off, SEEK_SET);
    int used = 0; char line[512];
    while (fgets(line, sizeof line, f)) {
        *off = ftell(f);
        if (strstr(line, "dps") || strstr(line, "DP ")) {
            int n = (int)strlen(line);
            if (used + n + 1 < outcap) { memcpy(out + used, line, n); used += n; out[used++] = '\n'; }
        }
    }
    out[used] = 0; fclose(f);
    return used;
}

/* Extract a flat-JSON scalar (string or number) for "key" from j. */
static int jget(const char *j, const char *key, char *out, int cap) {
    const char *p = strstr(j, key);
    if (!p) return 0;
    p = strchr(p, ':'); if (!p) return 0; p++;
    while (*p == ' ' || *p == '\t') p++;
    int i = 0;
    if (*p == '"') { p++; while (*p && *p != '"' && i < cap - 1) out[i++] = *p++; out[i] = 0; return 1; }
    while (*p && *p != ',' && *p != '}' && *p != '\n' && i < cap - 1) out[i++] = *p++;
    out[i] = 0; return 1;
}

/* Map robot WorkStatus to the HA vacuum state vocabulary
 * (docked/returned/idle/paused/cleaning/returning/error). NULL = unknown. */
static const char *map_vac_state(const char *s) {
    if (!strncasecmp(s, "Charge", 6) || !strncasecmp(s, "Dock", 4) ||
        !strncasecmp(s, "Pile", 4))                                 return "docked";
    if (!strncasecmp(s, "Clean", 5) || !strncasecmp(s, "SmartClean", 10) ||
        !strncasecmp(s, "Relocation", 10) || !strncasecmp(s, "DustCollect", 11))
                                                                   return "cleaning";
    if (!strncasecmp(s, "Pause", 5))                                return "paused";
    if (!strncasecmp(s, "Return", 6) || !strncasecmp(s, "Back", 4) ||
        !strncasecmp(s, "GoDock", 6))                               return "returning";
    if (!strncasecmp(s, "Error", 5) || !strncasecmp(s, "Err", 3) ||
        !strncasecmp(s, "Fault", 5) || !strncasecmp(s, "Malfunction", 11))
                                                                    return "error";
    if (!strncasecmp(s, "Idle", 4) || !strncasecmp(s, "Standby", 7) ||
        !strncasecmp(s, "Sleep", 5) || !strncasecmp(s, "Ready", 5)) return "idle";
    return NULL;
}

/* Publish robot state by parsing the last kBV_RobotState JSON in bvrobot.log. */
static void publish_state(mqtt_t *m) {
    static char buf[65536];
    FILE *f = fopen(BVLOG, "r");
    if (!f) return;
    fseek(f, 0, SEEK_END); long n = ftell(f);
    long off = (n > 65535) ? n - 65535 : 0;
    fseek(f, off, SEEK_SET);
    size_t rd = fread(buf, 1, n - off, f); fclose(f); buf[rd] = 0;

    char *p = NULL, *q = buf;
    while ((q = strstr(q, "kBV_RobotState")) != NULL) { p = q; q += 14; }
    if (!p) return;

    char v[64];
    if (jget(p, "\"BatteryLevel\"", v, sizeof v)) mqtt_publish(m, BASE_TOPIC "/battery", v, 0);
    if (jget(p, "\"FanStatus\"", v, sizeof v))   { for (char *c=v; *c; c++) if (*c>=65&&*c<=90) *c+=32; mqtt_publish(m, BASE_TOPIC "/fan", v, 0); }
    if (jget(p, "\"WorkStatus\"", v, sizeof v)) {
        const char *hv = map_vac_state(v);
        if (!hv) { for (char *c = v; *c; c++) if (*c >= 65 && *c <= 90) *c += 32; hv = v; }
        mqtt_publish(m, BASE_TOPIC "/state", hv, 0);          /* plain, for the sensor */
        char j[96]; snprintf(j, sizeof j, "{\"state\":\"%.32s\"}", hv);
        mqtt_publish(m, BASE_TOPIC "/vstate", j, 0);          /* JSON, for the vacuum entity */
    }
    if (jget(p, "\"ErrorInfo\"", v, sizeof v))     mqtt_publish(m, BASE_TOPIC "/error", v, 0);
    if (jget(p, "\"WarningInfo\"", v, sizeof v))   mqtt_publish(m, BASE_TOPIC "/warning", v, 0);
    /* water level lives in a separate MsgQ block; read it from the whole tail */
    char *w = strstr(buf, "\"WaterTankShift\"");
    if (w && jget(w, "\"WaterTankShift\"", v, sizeof v)) { for (char *c=v; *c; c++) if (*c>=65&&*c<=90) *c+=32; mqtt_publish(m, BASE_TOPIC "/water", v, 0); }
}

/* Speak is not native: play a bundled wav via ALSA aplay. */
#define SOUND_DIR "/overlay/usr/default"
static int bv_play_sound(const char *name) {
    char path[256]; snprintf(path, sizeof path, "%s/%.64s.wav", SOUND_DIR, name);
    pid_t p = fork();
    if (p == 0) { execl("/usr/bin/aplay", "aplay", path, (char *)0); _exit(127); }
    return p > 0 ? 0 : -1;
}

/* Send a raw JSON command over MsgQ (mtype 16). */
static int bv_send_json(const char *json) {
    struct { long mtype; char mtext[512]; } msg;
    msg.mtype = MT_CMD;
    strncpy(msg.mtext, json, sizeof msg.mtext - 1);
    msg.mtext[sizeof msg.mtext - 1] = 0;
    if (msgsnd(MQ_CMD, &msg, (int)strlen(json) + 1, IPC_NOWAIT) < 0) {
        loge("msgsnd json failed: %s", strerror(errno)); return -1; }
    return 0;
}

/* HA vacuum verb -> robot Cmd name. Verbs are WorkStatus values from the
 * Str2CtrlCmd table; dock verb captured live from Tuya DP 3 (kSwitchCharge):
 * ProcCharging -> mtype 1 {"WorkStatus":"BackCharging"} -> cmd [8:BackCharging]. */
static const char *translate_cmd(const char *ha) {
    static const struct { const char *ha, *cmd; } M[] = {
        /* movement verbs are WorkStatus values (Str2CtrlCmd table) */
        {"start", "SmartClean"}, {"pause", "Pause"}, {"stop", "Stop"},
        {"return_to_dock", "BackCharging"}, {"return_to_base", "BackCharging"},
        {"dock", "BackCharging"},
        {"find", "find"},
        {"set_volume", "kSet_Volume"}, {"map_change", "map_change"},
    };
    for (unsigned i = 0; i < sizeof M / sizeof M[0]; i++)
        if (!strcmp(ha, M[i].ha)) return M[i].cmd;
    return ha;
}

static int bv_send_command(const char *name, const char *arg) {
    /* Optional helper override. */
    if (access(CMD_HELPER, X_OK) == 0) {
        pid_t p = fork();
        if (p == 0) { execl(CMD_HELPER, CMD_HELPER, name, arg ? arg : (char *)0, (char *)0); _exit(127); }
        if (p > 0) return 0;
    }
    /* Real path: SysV MsgQ queue 0. Movement verbs go as mtype 1
     * (kYG_DeviceCtrl) {"ProtocolVersion","WorkStatus":...}; everything else
     * as mtype 16 {"Cmd":...,"ProtocolVersion":"2.0"} (both captured live). */
    static const char *MV[] = {"SmartClean", "SpotClean", "RoomClean", "EdgeClean",
                               "Pause", "Stop", "BackCharging", "DustCollect", NULL};
    int mv = 0;
    for (int i = 0; MV[i]; i++) if (!strcmp(name, MV[i])) { mv = 1; break; }
    char json[256];
    if (mv) snprintf(json, sizeof json, "{\"ProtocolVersion\":\"2.0\",\"WorkStatus\":\"%s\"}", name);
    else if (arg && *arg) snprintf(json, sizeof json, "{\"Cmd\":\"%s\",\"Value\":%s,\"ProtocolVersion\":\"2.0\"}", name, arg);
    else                  snprintf(json, sizeof json, "{\"Cmd\":\"%s\",\"ProtocolVersion\":\"2.0\"}", name);
    struct { long mtype; char mtext[256]; } msg;
    msg.mtype = mv ? 1 : MT_CMD;
    strncpy(msg.mtext, json, sizeof msg.mtext - 1);
    msg.mtext[sizeof msg.mtext - 1] = 0;
    if (msgsnd(MQ_CMD, &msg, (int)strlen(json) + 1, IPC_NOWAIT) < 0) {
        loge("msgsnd cmd %s failed: %s", name, strerror(errno));
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------- discovery -- */
static void publish_discovery(mqtt_t *m) {
    char t[MAX_TOPIC], p[1024];
    const char *dev =
        "\"device\":{\"identifiers\":[\"x600\"],\"manufacturer\":\"Neatsvor\","
        "\"model\":\"X600\",\"name\":\"X600\"}";

    snprintf(t, sizeof t, DISC_PREFIX "/vacuum/%s/config", NODE_ID);
    snprintf(p, sizeof p,
        "{\"name\":\"Vacuum\",\"unique_id\":\"%s_vacuum\",\"object_id\":\"%s_vacuum\","
        "\"schema\":\"json\",\"state_topic\":\"%s/vstate\",\"command_topic\":\"%s/cmd\",%s}",
        NODE_ID, NODE_ID, BASE_TOPIC, BASE_TOPIC, dev);
    mqtt_publish(m, t, p, 1);

    const char *sensors[] = {"battery", "fan", "state", "error", "water"};
    const char *names[]   = {"Battery", "Fan", "State", "Error", "Water"};
    for (int i = 0; i < 5; i++) {
        snprintf(t, sizeof t, DISC_PREFIX "/sensor/%s_%s/config", NODE_ID, sensors[i]);
        snprintf(p, sizeof p,
            "{\"name\":\"%s\",\"unique_id\":\"%s_%s\",\"object_id\":\"%s_%s\","
            "\"state_topic\":\"%s/%s\",%s}",
            names[i], NODE_ID, sensors[i], NODE_ID, sensors[i], BASE_TOPIC, sensors[i], dev);
        mqtt_publish(m, t, p, 1);
    }

    /* water level as a controllable select */
    snprintf(t, sizeof t, DISC_PREFIX "/select/%s/config", NODE_ID);
    snprintf(p, sizeof p,
        "{\"name\":\"Water\",\"unique_id\":\"%s_water\",\"object_id\":\"%s_water\","
        "\"state_topic\":\"%s/water\",\"command_topic\":\"%s/water\","
        "\"options\":[\"off\",\"low\",\"high\",\"default\"],%s}",
        NODE_ID, NODE_ID, BASE_TOPIC, BASE_TOPIC, dev);
    mqtt_publish(m, t, p, 1);

    /* fan speed as a controllable select */
    snprintf(t, sizeof t, DISC_PREFIX "/select/%s_fan/config", NODE_ID);
    snprintf(p, sizeof p,
        "{\"name\":\"Fan\",\"unique_id\":\"%s_fan\",\"object_id\":\"%s_fan\","
        "\"state_topic\":\"%s/fan\",\"command_topic\":\"%s/fan\","
        "\"options\":[\"quiet\",\"normal\",\"strong\",\"max\"],%s}",
        NODE_ID, NODE_ID, BASE_TOPIC, BASE_TOPIC, dev);
    mqtt_publish(m, t, p, 1);
}

/* ---------------------------------------------------------------- main ---- */
int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN); /* broker may close; write returns EPIPE, we reconnect */
    config_t cfg = {"127.0.0.1", 1883, NULL, NULL, 5, 0};
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--host") && i + 1 < argc) cfg.host = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) cfg.port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) cfg.user = argv[++i];
        else if (!strcmp(argv[i], "--pass") && i + 1 < argc) cfg.pass = argv[++i];
        else if (!strcmp(argv[i], "--state-interval") && i + 1 < argc) cfg.state_interval = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--probe")) cfg.probe = 1;
    }
    /* empty --user/--pass mean "no credentials" */
    if (cfg.user && !*cfg.user) cfg.user = NULL;
    if (cfg.pass && !*cfg.pass) cfg.pass = NULL;

    if (cfg.probe) {
        char buf[4096];
        int n = bv_read_map(buf, sizeof buf, 3);
        printf("map reply: %d bytes\n", n);
        printf("state file: %s\n", access(STATE_FILE, R_OK) == 0 ? "present" : "missing");
        long off = 0; n = bv_tail_log(&off, buf, sizeof buf);
        printf("log tail: %d bytes\n%s\n", n, buf);
        return 0;
    }

    mqtt_t m = {0};
    m.fd = -1; m.keepalive = 60;
    snprintf(m.client_id, sizeof m.client_id, "x600bridge-%d", (int)getpid());

    /* connect (retry) */
    while (mqtt_connect(&m, cfg.host, cfg.port, cfg.user, cfg.pass) < 0) {
        loge("mqtt connect failed, retry in 5s"); sleep_s(5);
    }
    mqtt_subscribe(&m, BASE_TOPIC "/cmd");
    mqtt_subscribe(&m, BASE_TOPIC "/map_req");
    mqtt_subscribe(&m, BASE_TOPIC "/map_sel");
    mqtt_subscribe(&m, BASE_TOPIC "/rooms");
    mqtt_subscribe(&m, BASE_TOPIC "/say");
    mqtt_subscribe(&m, BASE_TOPIC "/water");
    mqtt_subscribe(&m, BASE_TOPIC "/fan");
    publish_discovery(&m);

    long log_off = 0, last_state = 0;
    char mapbuf[49152], hexbuf[98305], logbuf[2048], topic[MAX_TOPIC], payload[MAX_PAYLOAD];

    for (;;) {
        long now = now_s();
        /* periodic state/map */
        if (now - last_state >= cfg.state_interval) {
            last_state = now;
            int n = read_map_file(mapbuf, sizeof mapbuf);
            if (n > 0) { to_hex(mapbuf, n, hexbuf); mqtt_publish(&m, BASE_TOPIC "/map", hexbuf, 0); }
            n = bv_tail_log(&log_off, logbuf, sizeof logbuf);
            if (n > 0) mqtt_publish(&m, BASE_TOPIC "/dp_log", logbuf, 0);
            /* DP 6/7 carry the robot pose (0..9999); republish as "x,y". */
            {
                char px[16], py[16], pos[40];
                static char lastpos[40] = "";
                if (jget(logbuf, "\"6\":", px, sizeof px) && jget(logbuf, "\"7\":", py, sizeof py)) {
                    snprintf(pos, sizeof pos, "%s,%s", px, py);
                    if (strcmp(pos, lastpos)) {
                        snprintf(lastpos, sizeof lastpos, "%s", pos);
                        mqtt_publish(&m, BASE_TOPIC "/pos", pos, 0);
                    }
                }
            }
            publish_state(&m);   /* battery/fan/state/error from bvrobot.log JSON */
            /* (publish_state reads the log tail itself, so run it every interval) */
        }
        /* keepalive */
        if (now - m.last_ping >= m.keepalive / 2) {
            unsigned char pr = MQTT_PINGREQ;
            if (write(m.fd, &pr, 1) != 1) m.connected = 0;
            m.last_ping = now;
        }
        /* readable: mqtt */
        fd_set rf; FD_ZERO(&rf); FD_SET(m.fd, &rf);
        struct timeval tv = {1, 0};
        select(m.fd + 1, &rf, NULL, NULL, &tv);
        if (FD_ISSET(m.fd, &rf)) {
            int type = mqtt_read(&m, topic, NULL, payload, NULL);
            if (type < 0) { loge("mqtt lost, reconnect"); sleep_s(2);
                while (mqtt_connect(&m, cfg.host, cfg.port, cfg.user, cfg.pass) < 0) sleep_s(5);
                mqtt_subscribe(&m, BASE_TOPIC "/cmd"); publish_discovery(&m); continue; }
            if (type == MQTT_PUBLISH && (strstr(topic, "/cmd") || strstr(topic, "/map_req") ||
                                         strstr(topic, "/map_sel") || strstr(topic, "/rooms") ||
                                         strstr(topic, "/say") || strstr(topic, "/water") ||
                                         strstr(topic, "/fan"))) {
                char *colon = strchr(payload, ':');
                char name[64], arg[64]; name[0] = arg[0] = 0;
                if (payload[0] == '{') {
                    /* HA JSON-schema vacuum: {"command":"start","fan_speed":N} */
                    char *cst = strstr(payload, "\"command\":\"");
                    if (cst) { cst += 11; int i = 0;
                        while (cst[i] && cst[i] != '"' && i < 63) { name[i] = cst[i]; i++; }
                        name[i] = 0; }
                    char *fs = strstr(payload, "\"fan_speed\":");
                    if (fs) snprintf(arg, sizeof arg, "%s", fs + 12);
                } else if (colon) { int nl = (int)(colon - payload); if (nl > 63) nl = 63;
                    memcpy(name, payload, nl); name[nl] = 0;
                    snprintf(arg, sizeof arg, "%s", colon + 1); }
                else snprintf(name, sizeof name, "%.*s", (int)sizeof(name) - 1, payload);
                if (strstr(topic, "/map_req")) {
                    int n = read_map_file(mapbuf, sizeof mapbuf);
                    if (n > 0) { to_hex(mapbuf, n, hexbuf); mqtt_publish(&m, BASE_TOPIC "/map", hexbuf, 0); }
                    bv_send_command("map_change", arg[0] ? arg : NULL);
                }
                else if (strstr(topic, "/map_sel")) { char j[128]; snprintf(j, sizeof j, "{\"Cmd\":\"map_change\",\"MapId\":%s}", arg); bv_send_json(j); }
                else if (strstr(topic, "/rooms"))   { char j[256]; snprintf(j, sizeof j, "{\"Cmd\":\"zone_clean\",\"Rooms\":\"%.200s\"}", payload); bv_send_json(j); }
                else if (strstr(topic, "/say"))     bv_play_sound(payload);
                else if (strstr(topic, "/water")) {
                    const char *cmd = !strcmp(payload, "low")  ? "kSet_TankLow"  :
                                      !strcmp(payload, "high") ? "kSet_TankHigh" :
                                      !strcmp(payload, "off")  ? "kSet_TankOff"  :
                                      !strcmp(payload, "default") ? "kSet_TankDefault" : NULL;
                    if (cmd) bv_send_command(cmd, NULL);
                }
                else if (strstr(topic, "/fan")) {
                    const char *cmd = !strcmp(payload, "quiet")  ? "kSet_FanQuiet"  :
                                      !strcmp(payload, "normal") ? "kSet_FanNormal" :
                                      !strcmp(payload, "strong") ? "kSet_FanStrong" :
                                      !strcmp(payload, "max")    ? "kSet_FanMax"    : NULL;
                    if (cmd) bv_send_command(cmd, NULL);
                }
                else if (!strcmp(name, "set_fan_speed")) {
                    int fs = atoi(arg);
                    const char *cmd = fs <= 25 ? "kSet_FanQuiet" : fs <= 50 ? "kSet_FanNormal" :
                                      fs <= 75 ? "kSet_FanStrong" : "kSet_FanMax";
                    bv_send_command(cmd, NULL);
                }
                else bv_send_command(translate_cmd(name), arg[0] ? arg : NULL);
                char resp[128]; snprintf(resp, sizeof resp, "{\"cmd\":\"%s\"}", name);
                mqtt_publish(&m, BASE_TOPIC "/cmd_resp", resp, 0);
            }
        }
        if (!m.connected) { loge("mqtt down, reconnect"); sleep_s(2);
            while (mqtt_connect(&m, cfg.host, cfg.port, cfg.user, cfg.pass) < 0) sleep_s(5);
            mqtt_subscribe(&m, BASE_TOPIC "/cmd"); publish_discovery(&m); }
    }
    return 0;
}