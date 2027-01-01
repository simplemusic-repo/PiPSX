/*
 * bluetooth.c -- game controllers on the Pi's own radio, taken over from Pi4000
 *
 *   radio      BCM43438 (Pi 3) / BCM4345 (Pi 3+, Pi 4, 400): its Bluetooth half
 *              talks HCI over UART0 (GPIO 32/33, RTS/CTS on 30/31). Power by
 *              the firmware's GPIO expander (BT_ON = 128). At power-on it
 *              runs from ROM; the patch RAM (sys/bt/<chip>.hcd) goes in with
 *              Broadcom's vendor commands, then it resets.
 *   HCI        commands one at a time, events, ACL with the radio's credits.
 *   pairing    Secure Simple Pairing, "just works"; the link key is kept in
 *              sys/bluetooth.txt, so the controller comes back by itself.
 *   L2CAP      basic mode, signalling, two channels per device: HID control
 *              (PSM 0x11) and HID interrupt (PSM 0x13).
 *   HID        input reports of PS4 pads (0x01 / 0x11) and Switch Pro pads
 *              (0x3F / 0x30), with their clones; any other controller is
 *              asked over SDP how its reports are laid out (btpad.h).
 *
 * Runs on core 0 from bt_service(), never blocking for long: a state machine
 * plus a ring that the UART's interrupt fills.
 */
#include <stdint.h>
#include <string.h>
#include "btport.h"
#include "../core/pad.h"

#define UART0       (BT_PERI + 0x201000ul)
#define GPIO_BASE   (BT_PERI + 0x200000ul)

/* PL011 */
#define U_DR    0x00
#define U_FR    0x18
#define U_IBRD  0x24
#define U_FBRD  0x28
#define U_LCRH  0x2c
#define U_CR    0x30
#define U_IFLS  0x34
#define U_IMSC  0x38
#define U_ICR   0x44
#define FR_BUSY 0x08u
#define FR_RXFE 0x10u
#define FR_TXFF 0x20u

#define BT_ON_GPIO 128u                     /* firmware expander line 0 */
#define BAUD_FAST  921600u

static inline uint32_t ur(uint32_t off) { return *(volatile uint32_t *)(UART0 + off); }
static inline void uw(uint32_t off, uint32_t v) { *(volatile uint32_t *)(UART0 + off) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static inline uint32_t gr(uint32_t off) { return *(volatile uint32_t *)(GPIO_BASE + off); }
static inline void gw(uint32_t off, uint32_t v) { *(volatile uint32_t *)(GPIO_BASE + off) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static uint64_t now_ms(void) { return bt_micros() / 1000; }
static void spin_us(uint32_t us) { uint64_t end = bt_micros() + us; while (bt_micros() < end) ; }

/* ---- state, for the menu ---------------------------------------------------- */

enum { ST_IDLE, ST_PWR_OFF, ST_PWR_ON, ST_RESET, ST_VERSION, ST_PREBAUD, ST_MINI, ST_MINI_WAIT, ST_FW,
       ST_FW_WAIT, ST_RESET2, ST_BAUD, ST_CONFIG, ST_READY, ST_FAIL };
static int st = ST_IDLE;
static uint64_t st_t;                 /* when the current state began / its deadline */
static int retries;
static char fail_why[40];
static uint8_t bdaddr[6];
static char chip[16];
static uint32_t uart_clk;

static int enabled = 1;               /* options.bluetooth, taken over at once */
static uint64_t boot_t;               /* the first round */

#define MAXDEV 6
typedef struct {
    uint8_t  addr[6];
    uint8_t  psrm;
    uint16_t clkoff;
    uint32_t cod;
    char     name[32];
    int8_t   rssi;
    uint8_t  le, atype;               /* v1.85: found over Bluetooth LE; the kind of its address */
} found_t;
static found_t found[MAXDEV];
static int nfound;
static int scanning;                  /* inquiry running */
static uint64_t scan_end;
static int name_busy;                 /* v1.83: a name is being asked for: whose, since when */
static uint8_t name_addr[6];
static uint64_t name_t;
static uint8_t pick_addr[6];          /* the controller picked in the menu, and when: it may call us first */
static uint64_t pick_t;

#define MAXKEY 8
typedef struct { uint8_t addr[6]; uint8_t key[16]; uint8_t type; char name[32];
                 uint8_t le, atype, ediv[2], rnd[8], irk[16], hung; } lkey_t;      /* v1.85: for Bluetooth LE */
static lkey_t keys[MAXKEY];
static int nkeys, keys_loaded, keys_dirty;

#include "btpad.h"
#define MAXCONN 4
enum { PAD_UNKNOWN, PAD_DS4, PAD_SWITCH };
typedef struct {
    int      used;
    int      le;                      /* v1.85: over Bluetooth LE, the rest of it in les[] (btle.h) */
    uint16_t handle;
    uint8_t  addr[6];
    int      outgoing;                /* we paged it (pairing from the menu) */
    int      encrypted;
    int      auth_retried;            /* v1.12: an old link key was refused, paired anew once */
    uint16_t ctl_l, ctl_r, int_l, int_r;   /* local / remote CIDs */
    uint8_t  ctl_cfg, int_cfg;        /* bit 0: our config answered, bit 1: theirs answered */
    int      pad;
    int      hello;                   /* controller-specific start sent */
    uint32_t reports;
    uint8_t  sw_count;
    uint8_t  ds4_set;                 /* DS4: report rate and lamp sent */
    uint8_t  sw_full;                 /* Switch: times full mode (0x30) asked for */
    uint64_t sw_t;
    /* a Switch controller that answers, but sends nothing (sw_watch) */
    uint8_t  sw_live;                 /* a report of its own came since full mode was asked for */
    uint8_t  sw_step, sw_ack, sw_miss, sw_logged;
    uint32_t crc_ok, crc_bad;         /* DS4 0x11: reports whose CRC-32 matched / did not */
    char     name[32];
    int      name_ask;                /* v1.83: 1 its name is to be asked for */
    /* v1.80: any other controller is asked for its report descriptor (btpad.h) */
    uint16_t sdp_l, sdp_r;
    uint8_t  sdp_cfg, ask;            /* ask: 1 to be asked, 2 asked, 3 known, 4 it does not say */
    uint64_t ask_t;
    struct btpad bp;
    uint64_t since, crypted;          /* it called us, or is connected, since then; the link is encrypted since */
    int      came, nudged;            /* it came by itself; what we did for it: 1 encryption, 2 channels */
} conn_t;
/* one is asked at a time; what was learned stays until the Pi is off */
static struct btp_sdp sdp;
static conn_t *sdp_who;
static struct { int have, need; uint8_t b[704]; } joined[4];       /* of each controller: a packet that comes in pieces */
static struct { uint8_t addr[6]; struct btpad bp; } known[MAXCONN];
static unsigned known_n;
static conn_t conns[MAXCONN];

static int acl_mtu = 300, acl_credits = 4;

/* the last thing that happened, for the menu (German / English) */
static char msg_de[40], msg_en[40];
static void say(const char *de, const char *en, int code)
{
    char *o[2] = { msg_de, msg_en };
    const char *s2[2] = { de, en };
    for (int k = 0; k < 2; k++) {
        int i = 0;
        for (const char *p = s2[k]; *p && i < 32; p++) o[k][i++] = *p;
        if (code >= 0) { o[k][i++] = ' '; o[k][i++] = '('; o[k][i++] = "0123456789ABCDEF"[(code >> 4) & 15]; o[k][i++] = "0123456789ABCDEF"[code & 15]; o[k][i++] = ')'; }
        o[k][i] = 0;
    }
}
static uint8_t sig_id = 1;
static uint16_t next_cid = 0x0040;

/* ---- UART ----------------------------------------------------------------- */

static int use_flow = 0;              /* RTS/CTS: the Pi 3 B has no such wires; tried on the second attempt */
static uint32_t rx_total, tx_fail, rx_resync;    /* for the log */

static void uart_baud(uint32_t baud)
{
    uint32_t clk = uart_clk ? uart_clk : 48000000u;
    uint32_t div64 = (uint32_t)(((uint64_t)clk * 4u + baud / 2u) / baud);   /* clk / (16 baud) in 1/64 */
    for (int k = 0; k < 20000 && (ur(U_FR) & FR_BUSY); k++) spin_us(1);   /* never for ever: CTS may hold it */
    uw(U_CR, 0);
    uw(U_IMSC, 0);
    uw(U_ICR, 0x7ff);
    uw(U_IBRD, div64 >> 6);
    uw(U_FBRD, div64 & 63u);
    uw(U_LCRH, (3u << 5) | (1u << 4));              /* 8N1, FIFOs */
    uw(U_IFLS, 1u << 3);                              /* interrupt at 4 bytes, or when no more come */
    uw(U_IMSC, (1u << 4) | (1u << 6));
    uw(U_CR, (1u << 0) | (1u << 8) | (1u << 9) | (1u << 11) | (use_flow ? (1u << 14) | (1u << 15) : 0u));   /* on, TX, RX, RTS; RTS/CTS flow control */
}

static void pins_to_bt(void)
{
    /* GPIO 14/15 back to inputs: Emu68 had UART0 there for its messages */
    uint32_t f1 = gr(0x04);
    f1 &= ~((7u << 12) | (7u << 15));
    gw(0x04, f1);
    /* GPIO 30-33 ALT3: CTS0, RTS0, TXD0, RXD0 */
    uint32_t f3 = gr(0x0c);
    f3 &= ~0xfffu;
    f3 |= (7u << 0) | (7u << 3) | (7u << 6) | (7u << 9);
    gw(0x0c, f3);
#if RASPPI == 3
    /* pull-ups on CTS (30) and RXD (33), none on RTS (31) and TXD (32):
       GPPUD, wait, the pins' clock bits (bank 0: 0-31, bank 1: 32-53), release */
    gw(0x94, 2); spin_us(5);
    gw(0x98, 1u << 30); gw(0x9c, 1u << 1); spin_us(5);
    gw(0x94, 0); gw(0x98, 0); gw(0x9c, 0);
    gw(0x94, 0); spin_us(5);
    gw(0x98, 1u << 31); gw(0x9c, 1u << 0); spin_us(5);
    gw(0x94, 0); gw(0x98, 0); gw(0x9c, 0);
#else
    /* BCM2711: two bits per pin, 01 = pull-up. Pins 16-31 in 0xe8, 32-47 in 0xec */
    uint32_t p1 = gr(0xe8), p2 = gr(0xec);
    p1 &= ~((3u << 28) | (3u << 30)); p1 |= (1u << 28);              /* 30 up, 31 none */
    p2 &= ~((3u << 0) | (3u << 2));   p2 |= (1u << 2);               /* 32 none, 33 up */
    gw(0xe8, p1); gw(0xec, p2);
#endif
}

static int tx(const uint8_t *b, int n)
{
    for (int i = 0; i < n; i++) {
        uint64_t end = now_ms() + 20;               /* per byte: a 255-byte record takes 22 ms at 115200 */
        while (ur(U_FR) & FR_TXFF) if (now_ms() > end) { tx_fail++; return -1; }
        uw(U_DR, b[i]);
    }
    return 0;
}

/* ---- receive: H4 framing ---------------------------------------------------- */

static uint8_t rx[1100];
static int rxn, rxneed;

static void on_event(const uint8_t *e, int n);
static void on_acl(const uint8_t *a, int n);

static conn_t *conn_by_handle(uint16_t h);

/* After a lost byte the stream is out of step: a header that cannot be
   right (an event code that does not exist, an ACL handle no connection
   has) costs one byte and parsing goes on from the next. */
static int hdr_ok(void)
{
    if (rx[0] == 0x04) {
        uint8_t code = rx[1];
        return (code >= 0x01 && code <= 0x3f) || code == 0xff;
    }
    uint16_t h = (uint16_t)((rx[1] | rx[2] << 8) & 0x0fff);
    int len = rx[3] | rx[4] << 8;
    return conn_by_handle(h) != NULL && len <= 1021;
}

static void rx_byte(uint8_t c)
{
    uint8_t redo[8];
    int nredo = 0;
    for (;;) {
        if (!rxn) {
            if (c == 0x04 || c == 0x02) { rx[0] = c; rxn = 1; rxneed = c == 0x04 ? 3 : 5; }
        } else if (rxn >= (int)sizeof rx) {
            rxn = 0;
        } else {
            rx[rxn++] = c;
            if (rxn == rxneed && rxneed <= 5 && (rxneed == 3) == (rx[0] == 0x04)) {
                if (!hdr_ok()) {                          /* drop the type byte, look again */
                    rx_resync++;
                    nredo = rxn - 1;
                    for (int i = 0; i < nredo; i++) redo[i] = rx[1 + i];
                    rxn = 0;
                    goto next;
                }
                rxneed = rx[0] == 0x04 ? 3 + rx[2] : 5 + (rx[3] | rx[4] << 8);
                if (rxneed > (int)sizeof rx) { rxn = 0; goto next; }
            }
            if (rxn == rxneed) {
                if (rx[0] == 0x04) on_event(rx + 1, rxn - 1);
                else on_acl(rx + 1, rxn - 1);
                rxn = 0;
            }
        }
    next:
        if (!nredo) return;
        c = redo[0];
        for (int i = 1; i < nredo; i++) redo[i - 1] = redo[i];
        nredo--;
    }
}

/* The Pi 3 B's radio has no RTS/CTS wires, so nothing stops it while the
   16-byte receive FIFO is full: at 921600 baud that is 170 us. So the UART's
   interrupt (core 0) empties it into this ring; bt_service() parses. */
#define RING 32768u
static uint8_t ring[RING];
static volatile uint32_t ring_w, ring_r;
static volatile uint32_t rx_overrun, rx_ringfull;

static void rx_drain(void)
{
    uint32_t w = ring_w;
    for (int k = 0; k < 64 && !(ur(U_FR) & FR_RXFE); k++) {
        uint32_t d = ur(U_DR);
        if (d & 0x800u) rx_overrun++;               /* OE: bytes were lost */
        if (w - ring_r < RING) ring[w++ & (RING - 1)] = (uint8_t)d;
        else rx_ringfull++;
    }
    __atomic_store_n(&ring_w, w, __ATOMIC_RELEASE);
}

void bt_interrupt(void) { rx_drain(); uw(U_ICR, 0x7ffu & ~0x50u); }

static void rx_flush(void)
{
    bt_critical(1);
    rx_drain();
    ring_r = ring_w;
    bt_critical(0);
    rxn = 0;
}

static void rx_poll(void)
{
    uint32_t w = __atomic_load_n(&ring_w, __ATOMIC_ACQUIRE), r = ring_r;
    for (int k = 0; k < 2048 && r != w; k++) { rx_byte(ring[r & (RING - 1)]); r++; rx_total++; }
    ring_r = r;
}

/* ---- HCI commands: one in flight -------------------------------------------- */

static uint16_t cmd_wait;             /* opcode we wait for, 0 = free */
static uint64_t cmd_t;
static uint8_t  cmd_status;           /* status of the last completion */
static uint8_t  cmd_ret[64];          /* its return parameters */
static int      cmd_retn;
static int      cmd_done;

typedef struct { uint16_t op; uint8_t n; uint8_t p[40]; } qcmd_t;
static qcmd_t q[24];
static int qh, qt;

static uint8_t accepted[6];           /* the last one we said yes to */
static int cmd_send_now(uint16_t op, const uint8_t *p, int n)
{
    if (op == 0x0409) memcpy(accepted, p, 6);
    uint8_t b[4 + 255];
    b[0] = 0x01; b[1] = (uint8_t)op; b[2] = (uint8_t)(op >> 8); b[3] = (uint8_t)n;
    if (n) memcpy(b + 4, p, (size_t)n);
    cmd_wait = op; cmd_t = now_ms(); cmd_done = 0;
    return tx(b, 4 + n);
}

static void cmd(uint16_t op, const uint8_t *p, int n)
{
    if (((qt + 1) % 24) == qh) return;
    q[qt].op = op; q[qt].n = (uint8_t)n;
    if (n) memcpy(q[qt].p, p, (size_t)n);
    qt = (qt + 1) % 24;
}
static void cmd0(uint16_t op) { cmd(op, NULL, 0); }

static void cmd_pump(void)
{
    if (cmd_wait) {
        if (now_ms() - cmd_t > 2000) { kprintf("[BT] command %04x: no answer\n", cmd_wait); cmd_wait = 0; }
        return;
    }
    if (qh == qt) return;
    qcmd_t *c = &q[qh];
    qh = (qh + 1) % 24;
    cmd_send_now(c->op, c->p, c->n);
}

/* ---- link keys: sys/bluetooth.txt ------------------------------------------ */

static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static const char hexd[] = "0123456789ABCDEF";

static void addr_text(char *o, const uint8_t *a)       /* a[] is little-endian, as on the wire */
{
    for (int i = 5; i >= 0; i--) { *o++ = hexd[a[i] >> 4]; *o++ = hexd[a[i] & 15]; if (i) *o++ = ':'; }
    *o = 0;
}

static void keys_load(void)
{
    keys_loaded = 1;
    static char t[2048];
    int n = bt_load("bluetooth.txt", t, sizeof t - 1);
    if (n <= 0) return;
    t[n] = 0;
    char *p = t;
    while (*p && nkeys < MAXKEY) {
        char *l = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        /* AA:BB:CC:DD:EE:FF <32 hex key> <type> <name> */
        if (strlen(l) < 52) continue;
        lkey_t *k = &keys[nkeys];
        int ok = 1;
        for (int i = 0; i < 6 && ok; i++) {
            int h = hexv(l[i * 3]), g = hexv(l[i * 3 + 1]);
            if (h < 0 || g < 0) ok = 0; else k->addr[5 - i] = (uint8_t)(h << 4 | g);
        }
        if (!ok || l[17] != ' ') continue;
        char *s = l + 18;
        for (int i = 0; i < 16 && ok; i++) {
            int h = hexv(s[i * 2]), g = hexv(s[i * 2 + 1]);
            if (h < 0 || g < 0) ok = 0; else k->key[i] = (uint8_t)(h << 4 | g);
        }
        if (!ok || s[32] != ' ') continue;
        k->type = (uint8_t)hexv(s[33]);
        char *nm = s + 34;
        while (*nm == ' ') nm++;
        if (k->type == 14 || k->type == 15) {          /* v1.85, LE: E or F, then <4 hex> <16 hex> <32 hex> <name> */
            uint8_t *o[3] = { k->ediv, k->rnd, k->irk }; static const int w[3] = { 2, 8, 16 };
            for (int v = 0; v < 3 && ok; v++) {
                for (int i = 0; i < w[v] && ok; i++) {
                    int h = hexv(nm[0]), g = h < 0 ? -1 : hexv(nm[1]);
                    if (g < 0) ok = 0; else { o[v][i] = (uint8_t)(h << 4 | g); nm += 2; }
                }
                if (ok && *nm++ != ' ') ok = 0;
            }
            if (!ok) continue;
            k->le = 1; k->atype = k->type & 1;
        } else k->le = 0;
        int j = 0;
        while (nm[j] && nm[j] != '\r' && j < 31) { k->name[j] = nm[j]; j++; }
        k->name[j] = 0;
        nkeys++;
    }
    kprintf("[BT] %d paired device(s) in bluetooth.txt\n", nkeys);
}

static void keys_save(void)
{
    static char t[2048];
    int n = 0;
    const char *hd = "# PiPSX Bluetooth: paired devices (address key type name)\r\n";
    while (*hd) t[n++] = *hd++;
    for (int i = 0; i < nkeys; i++) {
        lkey_t *k = &keys[i];
        addr_text(t + n, k->addr); n += 17;
        t[n++] = ' ';
        for (int j = 0; j < 16; j++) { t[n++] = hexd[k->key[j] >> 4]; t[n++] = hexd[k->key[j] & 15]; }
        t[n++] = ' ';
        t[n++] = hexd[k->type & 15];
        t[n++] = ' ';
        if (k->le) {
            const uint8_t *o[3] = { k->ediv, k->rnd, k->irk }; static const int w[3] = { 2, 8, 16 };
            for (int v = 0; v < 3; v++) { for (int j = 0; j < w[v]; j++) { t[n++] = hexd[o[v][j] >> 4]; t[n++] = hexd[o[v][j] & 15]; } t[n++] = ' '; }
        }
        for (int j = 0; k->name[j]; j++) t[n++] = k->name[j];
        t[n++] = '\r'; t[n++] = '\n';
    }
    if (bt_save("bluetooth.txt", t, n)) kprintf("[BT] bluetooth.txt: cannot write\n");
}

static lkey_t *key_find(const uint8_t *a)
{
    for (int i = 0; i < nkeys; i++) if (!keys[i].le && !memcmp(keys[i].addr, a, 6)) return &keys[i];
    return NULL;
}

/* ---- connections, ACL, L2CAP ------------------------------------------------ */

static conn_t *conn_by_handle(uint16_t h)
{
    for (int i = 0; i < MAXCONN; i++) if (conns[i].used && conns[i].handle == h) return &conns[i];
    return NULL;
}
static conn_t *conn_by_addr(const uint8_t *a)
{
    for (int i = 0; i < MAXCONN; i++) if (conns[i].used && !memcmp(conns[i].addr, a, 6)) return &conns[i];
    return NULL;
}
/* v1.83 (issue #56): a name is known if it is one - "?" stood for "did not say" */
static int name_ok(const char *n) { return n[0] && !(n[0] == '?' && !n[1]); }

static conn_t *conn_new(const uint8_t *a)
{
    conn_t *c = conn_by_addr(a);
    if (c) return c;
    for (int i = 0; i < MAXCONN; i++) if (!conns[i].used) {
        memset(&conns[i], 0, sizeof conns[i]);
        conns[i].used = 1;
        memcpy(conns[i].addr, a, 6);
        conns[i].handle = 0xffff;
        lkey_t *k = key_find(a);
        if (k) memcpy(conns[i].name, k->name, sizeof conns[i].name);
        for (int j = 0; j < nfound; j++) if (!memcmp(found[j].addr, a, 6) && name_ok(found[j].name))
            memcpy(conns[i].name, found[j].name, sizeof conns[i].name);
        return &conns[i];
    }
    return NULL;
}

static void acl_send(conn_t *c, uint16_t cid, const uint8_t *p, int n)
{
    if (!c || c->handle == 0xffff || n + 4 > acl_mtu) return;
    if (acl_credits <= 0) { kprintf("[BT] no ACL credits, packet dropped\n"); return; }
    uint8_t b[5 + 4 + 300];
    int len = n + 4;
    b[0] = 0x02;
    b[1] = (uint8_t)c->handle; b[2] = (uint8_t)((c->handle >> 8) & 0x0f) | 0x20;   /* PB = first, flushable */
    b[3] = (uint8_t)len; b[4] = (uint8_t)(len >> 8);
    b[5] = (uint8_t)n; b[6] = (uint8_t)(n >> 8);
    b[7] = (uint8_t)cid; b[8] = (uint8_t)(cid >> 8);
    memcpy(b + 9, p, (size_t)n);
    if (tx(b, 9 + n) == 0) acl_credits--;
}

static void sig_send(conn_t *c, uint8_t code, uint8_t id, const uint8_t *d, int n)
{
    uint8_t b[64];
    b[0] = code; b[1] = id; b[2] = (uint8_t)n; b[3] = 0;
    memcpy(b + 4, d, (size_t)n);
    acl_send(c, 0x0001, b, 4 + n);
}

static void l2_connect(conn_t *c, uint16_t psm)
{
    uint16_t lc = next_cid++;
    if (psm == 0x11) c->ctl_l = lc; else if (psm == 0x01) c->sdp_l = lc; else c->int_l = lc;
    uint8_t d[4] = { (uint8_t)psm, (uint8_t)(psm >> 8), (uint8_t)lc, (uint8_t)(lc >> 8) };
    sig_send(c, 0x02, sig_id++, d, 4);
    kprintf("[BT] L2CAP: opening PSM %02x\n", psm);
}

static void l2_config(conn_t *c, uint16_t rcid)
{
    uint8_t d[8] = { (uint8_t)rcid, (uint8_t)(rcid >> 8), 0, 0, 0x01, 0x02, (uint8_t)(672 & 0xff), (uint8_t)(672 >> 8) };
    sig_send(c, 0x04, sig_id++, d, 8);
}

static void hid_out(conn_t *c, const uint8_t *p, int n)    /* on the interrupt channel */
{
    if (c->int_r && c->int_cfg == 3) acl_send(c, c->int_r, p, n);
}

static void pad_hello(conn_t *c);

/* a PS4's or a Switch controller is read as ever; any other is asked */
static int bt_unknown(const conn_t *c)
{
    if (!c->name[0] || strstr(c->name, "Pro Controller") || strstr(c->name, "Joy-Con")) return 0;
    return !strstr(c->name, "Wireless Controller") || strstr(c->name, "Xbox") != NULL;
}
static void sdp_send(conn_t *c)
{
    uint8_t q[40];
    int n = btp_ask(&sdp, q);
    acl_send(c, c->sdp_r, q, n);
}
static void sdp_end(conn_t *c, int res)
{
    c->ask = (uint8_t)res;
    if (c->sdp_l && c->sdp_r) {
        uint8_t d[4] = { (uint8_t)c->sdp_r, (uint8_t)(c->sdp_r >> 8), (uint8_t)c->sdp_l, (uint8_t)(c->sdp_l >> 8) };
        sig_send(c, 0x06, sig_id++, d, 4);
    }
    c->sdp_l = c->sdp_r = 0; c->sdp_cfg = 0;
    if (sdp_who == c) sdp_who = NULL;
    if (res == 4) for (unsigned i = 0; i < known_n; i++) if (!memcmp(known[i].addr, c->addr, 6)) {      /* no answer now, but it had one before */
        c->bp = known[i].bp; c->ask = 3; return;
    }
    if (res == 4) kprintf("[BT] %s: does not say how its reports are laid out - read as a PS4 controller's\n", c->name);
}
static void sdp_data(conn_t *c, const uint8_t *p, int n)
{
    if (c != sdp_who || c->ask != 2) return;
    int r = btp_answer(&sdp, p, (unsigned)n);
    if (r == 0) { sdp_send(c); return; }
    unsigned l = 0;
    const uint8_t *d = r > 0 ? btp_desc(&sdp, &l) : NULL;
    if (d) for (unsigned i = 0; i < l; i += 32) {              /* for the log: what it said */
        char t[72]; int k = 0;
        for (unsigned j = i; j < l && j < i + 32; j++) { t[k++] = "0123456789abcdef"[d[j] >> 4]; t[k++] = "0123456789abcdef"[d[j] & 15]; }
        t[k] = 0;
        kprintf("[BT] descriptor %s\n", t);
    }
    int nin = (c->name[0] == '8' && (c->name[1] | 32) == 'b');    /* 8BitDo, 8Bitdo */
    if (!d || !btp_parse(&c->bp, d, l, nin)) { c->bp.ok = 0; sdp_end(c, 4); return; }
    kprintf("[BT] %s: %d buttons, %s\n", c->name, c->bp.nb, c->bp.ok == 2 ? "laid out as a PS4 controller's" : "read as it says");
    unsigned k = 0;
    while (k < known_n && memcmp(known[k].addr, c->addr, 6)) k++;
    if (k == MAXCONN) k = 0;
    if (k == known_n) known_n++;
    memcpy(known[k].addr, c->addr, 6); known[k].bp = c->bp;
    sdp_end(c, 3);
}
/* from the loop: ask, and do not wait for ever */
static void sdp_service(void)
{
    uint64_t t = now_ms();
    if (sdp_who && !sdp_who->used) sdp_who = NULL;
    if (sdp_who) { if (t - sdp_who->ask_t > 3000) sdp_end(sdp_who, 4); return; }
    for (int i = 0; i < MAXCONN; i++) {
        conn_t *c = &conns[i];
        if (!c->used || c->ask != 1 || t - c->ask_t < 100) continue;
        memset(&sdp, 0, sizeof sdp);
        sdp_who = c; c->ask = 2; c->ask_t = t; c->sdp_cfg = 0; c->sdp_r = 0;
        l2_connect(c, 0x01);
        return;
    }
}

static void chan_ready(conn_t *c)
{
    if (c->sdp_l && c->sdp_cfg == 3 && c->ask == 2 && !sdp.tid) sdp_send(c);
    if (c->outgoing && c->ctl_cfg == 3 && !c->int_l) l2_connect(c, 0x13);
    if (c->ctl_cfg == 3 && c->int_cfg == 3 && !c->hello) {
        c->hello = 1;
        kprintf("[BT] %s: HID channels open\n", c->name[0] ? c->name : "controller");
        say("Controller bereit", "controller ready", -1);
        pad_hello(c);
        if (bt_unknown(c)) {
            c->ask = 1; c->ask_t = now_ms();          /* every time: the same controller can be switched to another mode */
        }
    }
}

static void on_signal(conn_t *c, const uint8_t *s, int n)
{
    while (n >= 4) {
        uint8_t code = s[0], id = s[1];
        int len = s[2] | s[3] << 8;
        const uint8_t *d = s + 4;
        if (len + 4 > n) return;
        switch (code) {
        case 0x02: {                                 /* connection request */
            uint16_t psm = (uint16_t)(d[0] | d[1] << 8), scid = (uint16_t)(d[2] | d[3] << 8);
            uint16_t lc = next_cid++;
            uint16_t res = 0;
            if (psm == 0x11) { c->ctl_l = lc; c->ctl_r = scid; c->ctl_cfg = 0; }
            else if (psm == 0x13) { c->int_l = lc; c->int_r = scid; c->int_cfg = 0; }
            else res = 2;                            /* PSM not supported */
            uint8_t r[8] = { (uint8_t)lc, (uint8_t)(lc >> 8), (uint8_t)scid, (uint8_t)(scid >> 8),
                             (uint8_t)res, 0, 0, 0 };
            if (res) r[0] = r[1] = 0;
            sig_send(c, 0x03, id, r, 8);
            if (!res) l2_config(c, scid);
            kprintf("[BT] L2CAP: device opens PSM %02x%s\n", psm, res ? " - refused" : "");
            break;
        }
        case 0x03: {                                 /* connection response */
            uint16_t dcid = (uint16_t)(d[0] | d[1] << 8), scid = (uint16_t)(d[2] | d[3] << 8);
            uint16_t res = (uint16_t)(d[4] | d[5] << 8);
            if (res == 1) break;                     /* pending */
            if (res && scid == c->sdp_l && scid) { c->sdp_l = 0; sdp_end(c, 4); break; }
            if (res) { kprintf("[BT] L2CAP: refused (%d)\n", res); say("Kanal abgelehnt", "channel refused", res); break; }
            if (scid == c->ctl_l) { c->ctl_r = dcid; l2_config(c, dcid); }
            else if (scid == c->int_l) { c->int_r = dcid; l2_config(c, dcid); }
            else if (scid && scid == c->sdp_l) { c->sdp_r = dcid; l2_config(c, dcid); }
            break;
        }
        case 0x04: {                                 /* configuration request: take theirs */
            uint16_t dcid = (uint16_t)(d[0] | d[1] << 8);
            uint16_t rc = dcid == c->ctl_l ? c->ctl_r : dcid == c->int_l ? c->int_r : dcid == c->sdp_l ? c->sdp_r : 0;
            uint8_t r[6] = { (uint8_t)rc, (uint8_t)(rc >> 8), 0, 0, 0, 0 };
            sig_send(c, 0x05, id, r, 6);
            if (dcid == c->ctl_l) c->ctl_cfg |= 2;
            else if (dcid == c->int_l) c->int_cfg |= 2;
            else if (dcid && dcid == c->sdp_l) c->sdp_cfg |= 2;
            chan_ready(c);
            break;
        }
        case 0x05: {                                 /* configuration response */
            uint16_t scid = (uint16_t)(d[0] | d[1] << 8);
            if (scid == c->ctl_l) c->ctl_cfg |= 1;
            else if (scid == c->int_l) c->int_cfg |= 1;
            else if (scid && scid == c->sdp_l) c->sdp_cfg |= 1;
            chan_ready(c);
            break;
        }
        case 0x06: {                                 /* disconnection request */
            uint8_t r[4] = { d[0], d[1], d[2], d[3] };
            sig_send(c, 0x07, id, r, 4);
            uint16_t dcid = (uint16_t)(d[0] | d[1] << 8);
            if (dcid == c->ctl_l) { c->ctl_l = c->ctl_r = 0; c->ctl_cfg = 0; }
            if (dcid == c->int_l) { c->int_l = c->int_r = 0; c->int_cfg = 0; }
            if (dcid && dcid == c->sdp_l) { c->sdp_l = c->sdp_r = 0; sdp_end(c, c->ask == 2 ? 4 : c->ask); }
            break;
        }
        case 0x0a: {                                 /* information request: nothing extra */
            uint8_t r[4] = { d[0], d[1], 1, 0 };
            sig_send(c, 0x0b, id, r, 4);
            break;
        }
        case 0x07: case 0x0b: case 0x01: break;
        default: {
            uint8_t r[2] = { 0, 0 };                 /* command not understood */
            sig_send(c, 0x01, id, r, 2);
        }
        }
        s += 4 + len; n -= 4 + len;
    }
}

/* ---- the controllers ---------------------------------------------------------- */

static conn_t *pad_cur;                           /* the controller being read */

static void pad_publish(uint32_t raw, int left, int right, int up, int down, int x, int y)
{
    if (!pad_cur) return;
    pad_set_name(4 + (int)(pad_cur - conns), pad_cur->name[0] ? pad_cur->name : "Bluetooth");
    pad_set(4 + (int)(pad_cur - conns), 1,
            (raw & 0x1fffu) | (left ? PAD_LEFT : 0u) | (right ? PAD_RIGHT : 0u) | (up ? PAD_UP : 0u) | (down ? PAD_DOWN : 0u), x, y);
}

static void pad_right_stick(int x, int y) { if (pad_cur) pad_set_right(4 + (int)(pad_cur - conns), 1, x, y); }
static void pad_described(conn_t *c, uint8_t id, const uint8_t *d, int n)       /* read as its report descriptor says */
{
    uint32_t raw; int dir;
    if (!btp_read(&c->bp, id, d, (unsigned)n, &raw, &dir)) return;
    pad_right_stick(c->bp.sx[2], c->bp.sx[3]);
    pad_publish(raw, dir & 1, dir >> 1 & 1, dir >> 2 & 1, dir >> 3 & 1, c->bp.sx[0], c->bp.sx[1]);
}

static void hat_dirs(int hat, int *l, int *r, int *u, int *d)
{
    /* 0 up, 1 up-right ... 7 up-left, else none */
    static const uint8_t m[8] = { 0x1, 0x9, 0x8, 0xa, 0x2, 0x6, 0x4, 0x5 };   /* bit0 up, 1 down, 2 left, 3 right */
    if (hat < 0 || hat > 7) return;
    if (m[hat] & 1) *u = 1;
    if (m[hat] & 2) *d = 1;
    if (m[hat] & 4) *l = 1;
    if (m[hat] & 8) *r = 1;
}

/* raw button numbers (bit n-1), the same for every pad:
   1 south (Cross / B), 2 east (Circle / A), 3 west (Square / Y), 4 north
   (Triangle / X), 5 L1, 6 R1, 7 L2, 8 R2, 9 Share / -, 10 Options / +,
   11 L3, 12 R3, 13 PS / Home */
static void pad_ds4(conn_t *c, const uint8_t *r, int n)
{
    if (n < 7) return;
    int lx = r[0], ly = r[1];
    uint8_t b0 = r[4], b1 = r[5], b2 = r[6];
    int L = 0, R = 0, U = 0, D = 0;
    hat_dirs(b0 & 15, &L, &R, &U, &D);
    uint32_t raw = 0;
    if (b0 & 0x20) raw |= 1u << 0;               /* cross */
    if (b0 & 0x40) raw |= 1u << 1;               /* circle */
    if (b0 & 0x10) raw |= 1u << 2;               /* square */
    if (b0 & 0x80) raw |= 1u << 3;               /* triangle */
    for (int i = 0; i < 8; i++) if (b1 & (1u << i)) raw |= 1u << (4 + i);   /* L1 R1 L2 R2 share options L3 R3 */
    if (b2 & 1) raw |= 1u << 12;                 /* PS */
    (void)c;
    pad_right_stick(r[2] * 257 - 32768, r[3] * 257 - 32768);
    pad_publish(raw, L, R, U, D, lx * 257 - 32768, ly * 257 - 32768);
}

static void pad_switch_simple(const uint8_t *r, int n)   /* report 0x3F */
{
    if (n < 11) return;
    uint8_t b0 = r[0], b1 = r[1];
    int L = 0, R = 0, U = 0, D = 0;
    hat_dirs(r[2] & 15, &L, &R, &U, &D);
    int lx = r[3] | r[4] << 8, ly = r[5] | r[6] << 8;
    uint32_t raw = 0;
    if (b0 & 0x01) raw |= 1u << 0;               /* B (south) */
    if (b0 & 0x02) raw |= 1u << 1;               /* A (east) */
    if (b0 & 0x04) raw |= 1u << 2;               /* Y (west) */
    if (b0 & 0x08) raw |= 1u << 3;               /* X (north) */
    if (b0 & 0x10) raw |= 1u << 4;               /* L */
    if (b0 & 0x20) raw |= 1u << 5;               /* R */
    if (b0 & 0x40) raw |= 1u << 6;               /* ZL */
    if (b0 & 0x80) raw |= 1u << 7;               /* ZR */
    if (b1 & 0x01) raw |= 1u << 8;               /* - */
    if (b1 & 0x02) raw |= 1u << 9;               /* + */
    if (b1 & 0x04) raw |= 1u << 10;              /* L stick */
    if (b1 & 0x08) raw |= 1u << 11;              /* R stick */
    if (b1 & 0x10) raw |= 1u << 12;              /* Home */
    pad_right_stick((r[7] | r[8] << 8) - 32768, (r[9] | r[10] << 8) - 32768);
    pad_publish(raw, L, R, U, D, lx - 32768, ly - 32768);
}

static void pad_switch_full(const uint8_t *r, int n)     /* report 0x30 / 0x21 */
{
    if (n < 11) return;
    uint8_t br = r[2], bm = r[3], bl = r[4];     /* right, middle, left button bytes */
    int L = !!(bl & 0x08), R = !!(bl & 0x04), U = !!(bl & 0x02), D = !!(bl & 0x01);
    int lx = r[5] | (r[6] & 0x0f) << 8, ly = r[6] >> 4 | r[7] << 4;   /* 12 bit, up = high */
    int x = (lx - 2048) * 24, y = (2048 - ly) * 24;                   /* the stick reaches about 1400 from the middle */
    if (x < -32767) x = -32767;
    if (x > 32767) x = 32767;
    if (y < -32767) y = -32767;
    if (y > 32767) y = 32767;
    uint32_t raw = 0;
    if (br & 0x04) raw |= 1u << 0;               /* B */
    if (br & 0x08) raw |= 1u << 1;               /* A */
    if (br & 0x01) raw |= 1u << 2;               /* Y */
    if (br & 0x02) raw |= 1u << 3;               /* X */
    if (bl & 0x40) raw |= 1u << 4;               /* L */
    if (br & 0x40) raw |= 1u << 5;               /* R */
    if (bl & 0x80) raw |= 1u << 6;               /* ZL */
    if (br & 0x80) raw |= 1u << 7;               /* ZR */
    if (bm & 0x01) raw |= 1u << 8;               /* - */
    if (bm & 0x02) raw |= 1u << 9;               /* + */
    if (bm & 0x08) raw |= 1u << 10;
    if (bm & 0x04) raw |= 1u << 11;
    if (bm & 0x10) raw |= 1u << 12;              /* Home */
    int rx = ((r[8] | (r[9] & 0x0f) << 8) - 2048) * 24, ry = (2048 - (r[9] >> 4 | r[10] << 4)) * 24;
    pad_right_stick(rx < -32767 ? -32767 : rx > 32767 ? 32767 : rx, ry < -32767 ? -32767 : ry > 32767 ? 32767 : ry);
    pad_publish(raw, L, R, U, D, x, y);
}

static void pad_hello(conn_t *c)
{
    /* Without knowing yet what it is, ask for what both kinds like:
       DS4: reading feature report 0x05 switches it to the full report 0x11.
       Switch Pro: player 1 lamp on (subcommand 0x30), so it stops blinking. */
    int is_sw = strstr(c->name, "Pro Controller") || strstr(c->name, "Joy-Con");
    int is_ds4 = strstr(c->name, "Wireless Controller") != NULL;
    uint8_t ds4[2] = { 0x43, 0x05 };              /* GET_REPORT, feature, id 5 */
    if (!is_sw && c->ctl_r && c->ctl_cfg == 3) acl_send(c, c->ctl_r, ds4, 2);
    if (is_ds4) return;
    uint8_t sw[12] = { 0xa2, 0x01, c->sw_count++ & 15, 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40, 0x30 };
    uint8_t swl[13];
    memcpy(swl, sw, 12); swl[12] = 0x01;
    hid_out(c, swl, 13);
}

static uint32_t crc32_bt(const uint8_t *p, int n, uint32_t crc)
{
    for (int i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
}

/* DS4 over Bluetooth: output report 0x11 with a CRC-32 - the lamp blue,
   player 1. The report rate is left to the controller: asking a clone for
   4 ms (v0.68) made it worse. */
static void ds4_setup(conn_t *c)
{
    uint8_t b[79];
    memset(b, 0, sizeof b);
    b[0] = 0xa2;
    uint8_t *r = b + 1;
    r[0] = 0x11;
    r[1] = 0xc0;                                  /* HID + CRC, its own report rate */
    r[3] = 0x07;                                  /* motors, lamp, blink */
    r[8] = 0x00; r[9] = 0x00; r[10] = 0x40;       /* blue */
    uint32_t crc = ~crc32_bt(b, 1 + 74, 0xffffffffu);
    r[74] = (uint8_t)crc; r[75] = (uint8_t)(crc >> 8); r[76] = (uint8_t)(crc >> 16); r[77] = (uint8_t)(crc >> 24);
    hid_out(c, b, 79);
    c->ds4_set = 1;
    kprintf("[BT] %s: DS4 - lamp blue\n", c->name[0] ? c->name : "controller");
}

/* Switch Pro: the simple report 0x3F comes only when something changes, so
   one lost report loses a button press for good. Full mode 0x30 sends the
   whole state 60 times a second: a lost one is replaced 16 ms later. */
static void sw_full_mode(conn_t *c)
{
    uint8_t b[13] = { 0xa2, 0x01, (uint8_t)(c->sw_count++ & 15), 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40, 0x03, 0x30 };
    hid_out(c, b, 13);
    c->sw_full++;
    c->sw_t = now_ms();
    kprintf("[BT] %s: Switch - full reports (0x30) asked for\n", c->name[0] ? c->name : "controller");
}

/* v1.99: some copies of the Switch Pro Controller take the lamp and full mode,
   answer both - and then never send a report. They seem to wait for more of what
   the console says. So, only when nothing at all came for a second: the longer
   start as Linux does it, each step after the answer to the one before; still
   nothing: the simple mode 0x3F, and besides we keep asking for its state.
   Every answer (0x21) carries the buttons. As soon as it sends reports by itself
   the asking ends. */
#define SW_POLL 9
static void sw_cmd(conn_t *c, const uint8_t *d, int n)
{
    uint8_t b[24] = { 0xa2, 0x01, (uint8_t)(c->sw_count++ & 15), 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40 };
    memcpy(b + 11, d, (size_t)n);
    hid_out(c, b, 11 + n);
    c->sw_ack = 0;
    c->sw_t = now_ms();
}
static void sw_watch(uint64_t t)
{
    static const struct { uint8_t n, d[6]; } k[SW_POLL] = {
        { 1, { 0x02 } },                               /* who are you */
        { 2, { 0x08, 0x00 } },                         /* no shipping mode */
        { 6, { 0x10, 0x3d, 0x60, 0x00, 0x00, 0x12 } }, /* the sticks' calibration */
        { 2, { 0x40, 0x01 } },                         /* motion sensor on */
        { 2, { 0x48, 0x01 } },                         /* rumble on */
        { 2, { 0x03, 0x30 } },                         /* full reports */
        { 2, { 0x30, 0x01 } },                         /* player 1 */
        { 0, { 0 } },                                  /* a second for it to begin */
        { 2, { 0x03, 0x3f } },                         /* simple reports */
    };
    for (int i = 0; i < MAXCONN; i++) {
        conn_t *c = &conns[i];
        if (!c->used || c->le || c->pad != PAD_SWITCH || !c->sw_full || c->sw_live || !c->int_r || c->int_cfg != 3 || acl_credits < 2) continue;
        uint64_t d = t - c->sw_t;
        const char *nm = c->name[0] ? c->name : "controller";
        if (c->sw_step == SW_POLL) {
            static const uint8_t ask = 0x00;           /* "only your state" */
            if (c->sw_ack) { if (d < 15) continue; c->sw_miss = 0; }
            else { if (d < (c->sw_miss < 10 ? 100u : 1000u)) continue; if (c->sw_miss < 200) c->sw_miss++; }
            sw_cmd(c, &ask, 1);
            continue;
        }
        if (!c->sw_step ? d < 1000 : k[c->sw_step - 1].n ? d < (c->sw_ack ? 60u : 400u) : d < 1000) continue;
        if (!c->sw_step) kprintf("[BT] %s: answers, but sends no reports - the longer start\n", nm);
        const uint8_t *q = k[c->sw_step].d; int n = k[c->sw_step].n;
        if (n) sw_cmd(c, q, n); else c->sw_t = t;
        if (q[0] == 0x03 && q[1] == 0x3f) { c->sw_full = 3; kprintf("[BT] %s: still none - simple reports, and its state is asked for\n", nm); }
        c->sw_step++;
    }
}

static void on_hid(conn_t *c, const uint8_t *p, int n)
{
    if (n < 2 || p[0] != 0xa1) return;           /* DATA | INPUT */
    uint8_t id = p[1];
    const uint8_t *r = p + 2;
    int m = n - 2;
    if (c->reports++ < 3 || (id == 0x21 && c->sw_step && c->sw_logged < 14 && ++c->sw_logged)) {
        char t[80]; int k = 0;
        for (int i = 0; i < n && i < 20; i++) { t[k++] = hexd[p[i] >> 4]; t[k++] = hexd[p[i] & 15]; t[k++] = ' '; }
        t[k] = 0;
        kprintf("[BT] %s: report %02x, %d bytes: %s\n", c->name[0] ? c->name : "controller", id, m, t);
    }
    pad_cur = c;
    /* DS4 0x11 carries a CRC-32 over A1 + the report. A report that bytes
       went missing from (receive overrun) had all buttons pressed at once in
       the v0.69 log: drop it, the next comes a few ms later. Some clones may
       get the CRC wrong: then it is not checked for that controller. */
    if (id == 0x11 && n >= 79) {
        uint32_t want = (uint32_t)p[75] | (uint32_t)p[76] << 8 | (uint32_t)p[77] << 16 | (uint32_t)p[78] << 24;
        uint32_t got = ~crc32_bt(p, 75, 0xffffffffu);
        if (got == want) { if (!c->crc_ok++) kprintf("[BT] %s: reports checked by CRC\n", c->name[0] ? c->name : "controller"); }
        else {
            c->crc_bad++;
            if (c->crc_ok) {
                static uint32_t said;
                if (++said <= 20 || said % 100 == 0)
                    kprintf("[BT] %s: damaged report dropped (%u so far)\n", c->name[0] ? c->name : "controller", (unsigned)said);
                return;
            }
            if (c->crc_bad == 20 && !c->crc_ok) kprintf("[BT] %s: its reports carry no valid CRC - not checked\n", c->name[0] ? c->name : "controller");
        }
    }
    else if (id == 0x11 && c->crc_ok) return;    /* cut short: damaged too */
    if (c->pad == PAD_UNKNOWN && ((c->ask == 3 && !c->bp.ids) || (id != 0x11 && id != 0x3f && id != 0x21 && id != 0x30))) {
        if (c->ask == 3 && c->bp.ok == 1) {      /* v1.80: as it said itself */
            int nid = !c->bp.ids;                /* no report ids: the data begins at once */
            pad_described(c, id, nid ? p + 1 : r, nid ? n - 1 : m);
            return;
        }
        if (c->ask == 1 || c->ask == 2) return;  /* it will say in a moment */
    }
    if (id == 0x21) c->sw_ack = 1;
    if ((id == 0x30 || id == 0x3f) && c->sw_full && !c->sw_live) {
        c->sw_live = 1;
        if (c->sw_step) kprintf("[BT] %s: sends reports now (%02x, step %d)\n", c->name[0] ? c->name : "controller", id, c->sw_step);
    }
    switch (id) {
    case 0x01: if (c->pad != PAD_SWITCH) { c->pad = PAD_DS4; pad_ds4(c, r, m); } break;
    case 0x11: c->pad = PAD_DS4; if (m > 2) pad_ds4(c, r + 2, m - 2); if (!c->ds4_set) ds4_setup(c); break;
    case 0x3f:
        c->pad = PAD_SWITCH; pad_switch_simple(r, m);
        if (c->sw_full < 3 && now_ms() - c->sw_t > 500) sw_full_mode(c);   /* still simple: ask (again) */
        break;
    case 0x21:
        c->pad = PAD_SWITCH; pad_switch_full(r, m);
        if (!c->sw_full) sw_full_mode(c);         /* the lamp was taken: now full mode */
        break;
    case 0x30: c->pad = PAD_SWITCH; pad_switch_full(r, m); break;
    default: break;
    }
}

static void next_name_request(void);
#include "btle.h"

/* a whole L2CAP packet: n bytes from its channel's number on */
static void l2_packet(conn_t *c, const uint8_t *p, int n)
{
    uint16_t cid = (uint16_t)(p[0] | p[1] << 8);
    p += 2; n -= 2;
    if (!cid) return;
    if (cid == 0x0001) on_signal(c, p, n);
    else if (cid == c->int_l) on_hid(c, p, n);
    else if (cid == c->sdp_l) sdp_data(c, p, n);          /* the control channel's answers say nothing of use */
}

/* The radio may hand a packet over in pieces, whenever it likes. Only the first
   has the length in front; the others are marked as continuations. (That this
   happens was found out by hrwath for Pi4000: the buttons went dead.) */
static void on_acl(const uint8_t *a, int n)
{
    if (n < 5) return;
    conn_t *c = conn_by_handle((uint16_t)((a[0] | a[1] << 8) & 0x0fff));
    if (!c) return;
    if (c->le) { le_acl(c, a, n); return; }
    int k = n - 4, i = (int)(c - conns);
    if ((a[1] & 0x30) != 0x10) {                          /* a beginning; what was not finished is lost */
        joined[i].have = 0;
        joined[i].need = k < 4 ? 0 : 4 + (a[4] | a[5] << 8);
        if (joined[i].need > (int)sizeof joined[i].b) joined[i].need = 0;
    }
    int room = joined[i].need - joined[i].have;
    if (room <= 0) return;
    if (k > room) k = room;
    memcpy(joined[i].b + joined[i].have, a + 4, (size_t)k);
    joined[i].have += k;
    if (joined[i].have < joined[i].need) return;
    joined[i].need = 0;
    if (joined[i].have >= 6) l2_packet(c, joined[i].b + 2, joined[i].have - 2);
}

/* ---- events ------------------------------------------------------------------ */

static void found_add(const uint8_t *a, uint8_t psrm, uint32_t cod, uint16_t clk, int8_t rssi, const uint8_t *eir, int eirn)
{
    if (!scanning) return;                          /* old news, or bytes out of step */
    if (((cod >> 8) & 0x1f) != 0x05) {             /* not a peripheral (TVs, phones ...): not shown */
        char t[20]; addr_text(t, a);
        kprintf("[BT] skipped %s class %06x\n", t, cod);
        return;
    }
    found_t *f = NULL;
    for (int i = 0; i < nfound; i++) if (!memcmp(found[i].addr, a, 6)) f = &found[i];
    if (!f) {
        if (nfound >= MAXDEV) return;
        f = &found[nfound++];
        memset(f, 0, sizeof *f);
        memcpy(f->addr, a, 6);
    }
    f->psrm = psrm; f->cod = cod; f->clkoff = clk; f->rssi = rssi;
    for (int i = 0; eir && i + 1 < eirn; ) {
        int l = eir[i];
        if (!l || i + 1 + l > eirn) break;
        if (eir[i + 1] == 0x09 || eir[i + 1] == 0x08) {
            int k = l - 1 < 31 ? l - 1 : 31;
            memcpy(f->name, eir + i + 2, (size_t)k); f->name[k] = 0;
        }
        i += 1 + l;
    }
    char t[20]; addr_text(t, a);
    kprintf("[BT] found %s class %06x \"%s\"\n", t, cod, f->name);
}

/* names are asked for one at a time: those found first, then connected
   controllers. One that came back by itself was never asked: it showed as "?",
   and one switched to another mode (8BitDo) kept its old name. */
static void next_name_request(void)
{
    if (name_busy || scanning) return;                 /* the radio does one of these at a time */
    for (int i = 0; i < MAXCONN; i++) if (conns[i].used && conns[i].outgoing && conns[i].handle == 0xffff) return;
    uint8_t p[10] = { 0 };
    int have = 0;
    for (int i = 0; i < nfound && !have; i++) if (!found[i].name[0] && !found[i].le) {
        memcpy(p, found[i].addr, 6);
        p[6] = found[i].psrm; p[8] = (uint8_t)found[i].clkoff; p[9] = (uint8_t)(found[i].clkoff >> 8);
        have = 1;
    }
    for (int i = 0; i < MAXCONN && !have; i++) if (conns[i].used && conns[i].handle != 0xffff && conns[i].name_ask) {
        conns[i].name_ask = 0;
        memcpy(p, conns[i].addr, 6);
        p[6] = 1;
        have = 1;
    }
    if (!have) return;
    memcpy(name_addr, p, 6);
    name_busy = 1; name_t = now_ms();
    cmd(0x0419, p, 10);
}

static int bt_unknown(const conn_t *c);
static void pad_hello(conn_t *c);

/* a connected controller's name has come: for the menu, the list, and for how
   it is read */
static void conn_named(conn_t *c, const char *n)
{
    if (!strcmp(c->name, n)) return;
    int was = c->name[0] ? bt_unknown(c) : -1;
    memcpy(c->name, n, sizeof c->name);
    lkey_t *k = key_find(c->addr);
    if (k && strcmp(k->name, n)) { memcpy(k->name, n, sizeof k->name); keys_dirty = 1; }
    if (!c->hello || was == bt_unknown(c)) return;
    if (bt_unknown(c)) {                               /* taken for a PS4's or a Switch one: ask it */
        c->pad = PAD_UNKNOWN;
        c->ask = 1; c->ask_t = now_ms();
    } else if (c->ask != 2) { c->ask = 0; c->bp.ok = 0; }
    pad_hello(c);
}

static void name_done(const uint8_t *addr, const char *raw)      /* raw: 0 = no answer */
{
    if (!name_busy || memcmp(addr, name_addr, 6)) return;
    name_busy = 0;
    char n[32];
    int k = 0;
    while (raw && k < 31 && raw[k]) { n[k] = (uint8_t)raw[k] < 32 ? ' ' : raw[k]; k++; }
    memset(n + k, 0, sizeof n - (size_t)k);
    kprintf("[BT] name: \"%s\"\n", k ? n : "?");
    for (int i = 0; i < nfound; i++) if (!memcmp(found[i].addr, addr, 6)) {
        if (k) memcpy(found[i].name, n, sizeof n);
        else if (!found[i].name[0]) { found[i].name[0] = '?'; found[i].name[1] = 0; }
    }
    conn_t *c = conn_by_addr(addr);
    if (c && k) conn_named(c, n);
    next_name_request();
}

static void auth_start(conn_t *c)
{
    uint8_t p[2] = { (uint8_t)c->handle, (uint8_t)(c->handle >> 8) };
    cmd(0x0411, p, 2);                            /* authentication requested */
}

static void on_event(const uint8_t *e, int n)
{
    uint8_t code = e[0];
    const uint8_t *p = e + 2;
    int len = e[1];
    if (len + 2 > n) return;
    switch (code) {
    case 0x0e:                                    /* command complete */
        if (len >= 3) {
            uint16_t op = (uint16_t)(p[1] | p[2] << 8);
            if (op && op == cmd_wait) {
                cmd_status = len > 3 ? p[3] : 0;
                cmd_retn = len - 4 > 0 ? (len - 4 < 64 ? len - 4 : 64) : 0;
                if (cmd_retn) memcpy(cmd_ret, p + 4, (size_t)cmd_retn);
                cmd_wait = 0; cmd_done = 1;
                if (op == 0x1009 && cmd_retn >= 6) memcpy(bdaddr, cmd_ret, 6);
                if (op == 0x1005 && cmd_retn >= 7) {
                    acl_mtu = cmd_ret[0] | cmd_ret[1] << 8;
                    acl_credits = cmd_ret[3] | cmd_ret[4] << 8;
                    if (acl_mtu > 300) acl_mtu = 300;
                }
                if (op == 0x2002 && !cmd_status && cmd_retn >= 3) {      /* v1.85: LE */
                    le_ok = 1;
                    le_mtu = cmd_ret[0] | cmd_ret[1] << 8; le_credits = cmd_ret[2];
                    if (!le_credits) le_mtu = 0;
                }
                if (op == 0x2018 && !cmd_status && cmd_retn >= 8 && le_pooln + 8 <= (int)sizeof le_pool) { memcpy(le_pool + le_pooln, cmd_ret, 8); le_pooln += 8; }
                if (cmd_status && st == ST_READY) kprintf("[BT] command %04x: error %02x\n", op, cmd_status);
            }
        }
        break;
    case 0x0f:                                    /* command status */
        if (len >= 4) {
            uint16_t op = (uint16_t)(p[2] | p[3] << 8);
            if (op == cmd_wait) { cmd_status = p[0]; cmd_wait = 0; cmd_done = 1; }
            if (p[0]) kprintf("[BT] command %04x: status %02x\n", op, p[0]);
            if (op == 0x0401 && p[0]) scanning = 0;
            if (op == 0x0419 && p[0]) name_done(name_addr, NULL);
            if (op == 0x0409 && p[0]) {           /* gone before we said yes: its place is free again */
                conn_t *c = conn_by_addr(accepted);
                if (c && !c->le && !c->outgoing && c->handle == 0xffff) c->used = 0;
            }
            if (op == 0x200d && p[0]) { conn_t *c = le_pending(); if (c) { if (c->outgoing) say("Verbinden abgelehnt", "connect refused", p[0]); c->used = 0; } }
            if (op == 0x0405 && p[0]) {
                say("Verbinden abgelehnt", "connect refused", p[0]);
                for (int i = 0; i < MAXCONN; i++) if (conns[i].used && !conns[i].le && conns[i].outgoing && conns[i].handle == 0xffff) conns[i].used = 0;
            }
        }
        break;
    case 0x13: {                                  /* number of completed packets */
        int k = p[0];
        for (int i = 0; i < k; i++) {
            conn_t *c = conn_by_handle((uint16_t)((p[1 + 4 * i] | p[1 + 4 * i + 1] << 8) & 0x0fff));
            *(c && c->le && le_mtu ? &le_credits : &acl_credits) += p[1 + 4 * i + 2] | p[1 + 4 * i + 3] << 8;
        }
        break;
    }
    case 0x01:                                    /* inquiry complete */
        if (le_ok && scanning && !le_phase) { le_search(); break; }     /* v1.85: now those with Bluetooth LE */
        scanning = 0;
        kprintf("[BT] search done: %d device(s)\n", nfound);
        say(nfound ? "Suche fertig" : "nichts gefunden", nfound ? "search done" : "nothing found", -1);
        next_name_request();
        break;
    case 0x02: {                                  /* inquiry result */
        int k = p[0];
        for (int i = 0; i < k; i++) {
            const uint8_t *a = p + 1 + 6 * i;
            uint8_t psrm = p[1 + 6 * k + i];
            const uint8_t *cd = p + 1 + 9 * k + 3 * i;
            uint16_t clk = (uint16_t)(p[1 + 12 * k + 2 * i] | p[1 + 12 * k + 2 * i + 1] << 8);
            found_add(a, psrm, (uint32_t)(cd[0] | cd[1] << 8 | cd[2] << 16), clk, 0, NULL, 0);
        }
        break;
    }
    case 0x22: {                                  /* inquiry result with RSSI */
        int k = p[0];
        for (int i = 0; i < k; i++) {
            const uint8_t *r = p + 1 + 14 * i;
            found_add(r, r[6], (uint32_t)(r[8] | r[9] << 8 | r[10] << 16), (uint16_t)(r[11] | r[12] << 8), (int8_t)r[13], NULL, 0);
        }
        break;
    }
    case 0x2f:                                    /* extended inquiry result */
        found_add(p + 1, p[7], (uint32_t)(p[9] | p[10] << 8 | p[11] << 16), (uint16_t)(p[12] | p[13] << 8),
                  (int8_t)p[14], p + 15, len - 15);
        break;
    case 0x07:                                    /* remote name */
        name_done(p + 1, p[0] ? NULL : (const char *)p + 7);
        break;
    case 0x04: {                                  /* connection request: a pad coming back */
        const uint8_t *a = p;
        uint8_t r[7];
        memcpy(r, a, 6); r[6] = 0x00;            /* we become master */
        char t[20]; addr_text(t, a);
        /* v1.83 (issue #56): only one we know - paired, or picked in the menu
           just now. Any other was let in too and paired itself anew, so a
           removed controller was back at the press of a button. */
        int known_one = key_find(a) || conn_by_addr(a) || (pick_t && now_ms() - pick_t < 60000u && !memcmp(pick_addr, a, 6));
        if (!known_one) {
            uint8_t rj[7]; memcpy(rj, a, 6); rj[6] = 0x0f; cmd(0x040a, rj, 7);
            kprintf("[BT] %s wants to connect: not paired - refused\n", t);
            say("nicht gekoppelt: erst suchen", "not paired: search first", -1);
            break;
        }
        conn_t *nc = p[9] == 0x01 ? conn_new(a) : NULL;
        if (nc) { nc->since = now_ms(); cmd(0x0409, r, 7); kprintf("[BT] %s wants to connect\n", t); }
        else { uint8_t rj[7]; memcpy(rj, a, 6); rj[6] = 0x0d; cmd(0x040a, rj, 7); }
        break;
    }
    case 0x03: {                                  /* connection complete */
        conn_t *c = conn_by_addr(p + 3);
        char t[20]; addr_text(t, p + 3);
        if (!c && !p[0]) { uint8_t d[3] = { p[1], p[2], 0x13 }; cmd(0x0406, d, 3); }      /* nobody's: not left hanging */
        if (!c) break;
        if (p[0]) { kprintf("[BT] %s: connection failed (%02x)\n", t, p[0]); say("Verbindung fehlgeschlagen", "connection failed", p[0]); c->used = 0; break; }
        c->handle = (uint16_t)((p[1] | p[2] << 8) & 0x0fff);
        kprintf("[BT] %s connected\n", t);
        say(c->outgoing ? "verbunden, koppelt..." : "verbunden", c->outgoing ? "connected, pairing..." : "connected", -1);
        c->since = now_ms(); c->came = !c->outgoing; c->nudged = 0;
        if (c->outgoing) auth_start(c);
        c->name_ask = !c->outgoing || !name_ok(c->name);
        next_name_request();
        break;
    }
    case 0x05: {                                  /* disconnection complete */
        conn_t *c = conn_by_handle((uint16_t)((p[1] | p[2] << 8) & 0x0fff));
        if (c) {
            kprintf("[BT] %s: disconnected (%02x)\n", c->name[0] ? c->name : "controller", p[3]);
            if (c->le && le_gone(c, p[3])) break;
            c->used = 0;
            pad_set(4 + (int)(c - conns), 0, 0, 0, 0);
            if (pad_cur == c) pad_cur = 0;
        }
        break;
    }
    case 0x17: {                                  /* link key request */
        lkey_t *k = key_find(p);
        if (k) { uint8_t r[22]; memcpy(r, p, 6); memcpy(r + 6, k->key, 16); cmd(0x040b, r, 22); }
        else cmd(0x040c, p, 6);
        break;
    }
    case 0x16: {                                  /* PIN code request (old pads): 0000 */
        uint8_t r[23];
        memset(r, 0, sizeof r);
        memcpy(r, p, 6); r[6] = 4; r[7] = r[8] = r[9] = r[10] = '0';
        cmd(0x040d, r, 23);
        break;
    }
    case 0x31: {                                  /* IO capability request */
        uint8_t r[9];
        memcpy(r, p, 6); r[6] = 0x03; r[7] = 0x00; r[8] = 0x04;   /* no input/output, no OOB, general bonding */
        cmd(0x042b, r, 9);
        break;
    }
    case 0x33: cmd(0x042c, p, 6); break;         /* user confirmation: just works */
    case 0x18: {                                  /* link key notification: keep it */
        lkey_t *k = key_find(p);
        if (!k) {
            if (nkeys >= MAXKEY) { memmove(&keys[0], &keys[1], sizeof keys[0] * (MAXKEY - 1)); nkeys--; }
            k = &keys[nkeys++];
            memset(k, 0, sizeof *k);
            memcpy(k->addr, p, 6);
        }
        memcpy(k->key, p + 6, 16);
        k->type = p[22];
        conn_t *c = conn_by_addr(p);
        if (c && c->name[0]) memcpy(k->name, c->name, sizeof k->name);
        if (c) c->since = now_ms();               /* only just paired: its time begins now */
        if (!k->name[0]) { k->name[0] = '?'; k->name[1] = 0; }
        if (c && !name_ok(k->name)) { c->name_ask = 1; next_name_request(); }
        keys_dirty = 1;
        kprintf("[BT] paired: \"%s\"\n", k->name);
        say("gekoppelt", "paired", -1);
        break;
    }
    case 0x06: {                                  /* authentication complete */
        conn_t *c = conn_by_handle((uint16_t)((p[1] | p[2] << 8) & 0x0fff));
        if (!c) break;
        if (p[0]) {
            /* v1.12: 05 authentication failure / 06 key missing - the pad
               forgot us (paired elsewhere, reset): our stored key is stale.
               Drop it and pair anew once, Secure Simple Pairing as for a
               new pad. Else hang up, so the pad does not stay half-connected
               (blinking) while the menu says "connected". */
            lkey_t *k = key_find(c->addr);
            if ((p[0] == 0x05 || p[0] == 0x06) && k && !c->auth_retried) {
                int i = (int)(k - keys);
                memmove(&keys[i], &keys[i + 1], sizeof keys[0] * (size_t)(nkeys - i - 1));
                nkeys--; keys_dirty = 1;
                c->auth_retried = 1;
                kprintf("[BT] old key refused (%02x) - pairing anew\n", p[0]);
                say("koppelt neu...", "pairing anew...", -1);
                auth_start(c);
                break;
            }
            if (c->nudged && (p[0] == 0x23 || p[0] == 0x2a)) break;            /* both at the same moment: its own goes on */
            kprintf("[BT] pairing failed (%02x)\n", p[0]);
            say("Koppeln fehlgeschlagen", "pairing failed", p[0]);
            uint8_t d[3] = { (uint8_t)c->handle, (uint8_t)(c->handle >> 8), 0x13 };   /* remote user ended */
            cmd(0x0406, d, 3);
            break;
        }
        uint8_t r[3] = { (uint8_t)c->handle, (uint8_t)(c->handle >> 8), 1 };
        cmd(0x0413, r, 3);                        /* encryption on */
        break;
    }
    case 0x08: {                                  /* encryption change */
        conn_t *c = conn_by_handle((uint16_t)((p[1] | p[2] << 8) & 0x0fff));
        if (c && c->le) { le_encrypted(c, p[0], p[3]); break; }
        if (!c || p[0]) break;
        c->encrypted = p[3]; c->crypted = now_ms();
        if (c->outgoing && c->encrypted && !c->ctl_l) l2_connect(c, 0x11);
        break;
    }
    case 0x3e: le_meta(p, len); break;            /* v1.85: LE */
    default: break;
    }
}

/* ---- start-up ------------------------------------------------------------------ */

static uint8_t fw[70000];
static int fwn, fwpos;

static const char *fw_name(uint16_t subver)
{
    switch (subver) {
    case 0x2209: return "BCM43430A1";             /* Pi 3 B, Zero W */
    case 0x6119: return "BCM4345C0";              /* Pi 3 B+, Pi 4 */
    case 0x6606: return "BCM4345C5";              /* Pi 400, CM4 */
    case 0x2122: return "BCM4343A2";
    case 0x2219: return "BCM43430B0";             /* Zero 2 W */
    default:     return NULL;
    }
}

static void fail(const char *why)
{
    int i = 0;
    while (why[i] && i < (int)sizeof fail_why - 1) { fail_why[i] = why[i]; i++; }
    fail_why[i] = 0;
    kprintf("[BT] off: %s\n", why);
    st = ST_FAIL;
}

static void go(int s) { st = s; st_t = now_ms(); }
static void menu_service(void);
static int bt_quiet(uint64_t t);
static void back_watch(uint64_t t);

static void bt_step(void);
void bt_service(int on)
{
    enabled = on;
    bt_step();
    if (st == ST_READY) sdp_service();
}

/* Some controllers that come back by themselves do not open their two channels,
   but wait for us to do it, connected and blinking (also found out by hrwath).
   And one that called, but was gone before we said yes, keeps its place for ever. */
static void back_watch(uint64_t t)
{
    for (int i = 0; i < MAXCONN; i++) {
        conn_t *c = &conns[i];
        if (!c->used || c->le) continue;
        if (c->handle == 0xffff) { if (!c->outgoing && c->since && t - c->since > 8000) c->used = 0; continue; }
        if (!c->came) continue;
        if (c->reports || c->hello) { c->came = 0; continue; }
        uint64_t d = t - c->since;
        /* first the encryption, then the channels; either only when it does nothing itself for a while */
        if (!c->ctl_l && d >= 700 && key_find(c->addr)) {
            if (!c->encrypted && c->nudged == 0) { c->nudged = 1; auth_start(c); }
            else if (c->encrypted && c->nudged < 2 && t - c->crypted >= 300) {
                c->nudged = 2; c->outgoing = 1;
                kprintf("[BT] %s: waits - we open its channels\n", c->name[0] ? c->name : "controller");
                l2_connect(c, 0x11);
            }
        }
        if (d > 10000) {
            uint8_t h[3] = { (uint8_t)c->handle, (uint8_t)(c->handle >> 8), 0x13 };
            kprintf("[BT] %s: connected, but silent - hung up\n", c->name[0] ? c->name : "controller");
            c->came = 0;
            cmd(0x0406, h, 3);
        }
    }
}

static void bt_step(void)
{
    if (!boot_t) boot_t = now_ms();
    if (!enabled && st == ST_IDLE) return;
    if (st == ST_FAIL) return;
    if (st >= ST_RESET) { rx_poll(); cmd_pump(); }
    uint64_t t = now_ms();

    switch (st) {
    case ST_IDLE: {
        if (t - boot_t < 3000) return;             /* USB and the card start first */
        keys_load();
        uart_clk = 48000000u;                      /* the firmware's UART clock on Pi 3 and Pi 4 */
        kprintf("[BT] starting: UART clock %u Hz, messages leave the serial port\n", uart_clk);
        bt_take_uart();
        spin_us(2000);
        {   /* v1.08: the firmware leaves the radio on - keep it on (output, high)
               and only switch it off and on again when it does not answer.
               Since the mailbox works on the Pi 4 the old off-50-ms-on cut it
               mid-boot: "no version" */
            int rc = bt_gpio(BT_ON_GPIO, 1);
            kprintf("[BT] BT_ON as output (on): %s\n", rc ? "firmware said no" : "ok");
        }
        go(ST_PWR_ON);
        break;
    }
    case ST_PWR_OFF:
        if (t - st_t < 500) return;                /* really off */
        { int rc = bt_gpio(BT_ON_GPIO, 1); kprintf("[BT] radio on%s\n", rc ? " - the firmware said no" : ""); }
        go(ST_PWR_ON);
        break;
    case ST_PWR_ON:
        if (t - st_t < 250u) return;
        pins_to_bt();
        uart_baud(115200);
        kprintf("[BT] UART0 on GPIO 30-33, 115200 baud\n");
        rx_flush();
        cmd_send_now(0x0c03, NULL, 0);            /* reset */
        go(ST_RESET);
        break;
    case ST_RESET:
        if (cmd_done) { cmd_done = 0; cmd_send_now(0x1001, NULL, 0); go(ST_VERSION); }
        else if (t - st_t > 1500) {
            kprintf("[BT] no answer: %u bytes came in, %u sends blocked, UART flags %03x, flow control %s\n",
                    rx_total, tx_fail, ur(U_FR), use_flow ? "on" : "off");
            if (++retries < 4) {
                if (retries == 2) use_flow = 1;                 /* Pi 3+ / Pi 4: with RTS/CTS */
                if (retries == 3) { use_flow = 0; uint32_t c = bt_uart_clock(); kprintf("[BT] UART clock from the firmware: %u Hz\n", c); if (c) uart_clk = c; }
                go(ST_PWR_ON);   /* v1.10: radio stays on - a power cut left it without a version */ kprintf("[BT] again (%d)\n", retries);
            }
            else fail("no answer from the radio");
        }
        break;
    case ST_VERSION:
        if (!cmd_done) {
            if (t - st_t > 1500) {
                if (++retries < 4) { go(ST_PWR_ON);   /* v1.10: radio stays on - a power cut left it without a version */ kprintf("[BT] no version - again (%d)\n", retries); }
                else fail("no version");
            }
            return;
        }
        cmd_done = 0;
        {
            uint16_t sub = cmd_retn >= 8 ? (uint16_t)(cmd_ret[6] | cmd_ret[7] << 8) : 0;
            const char *nm = fw_name(sub);
            int k = 0;
            const char *s = nm ? nm : "?";
            while (k < 15 && s[k]) { chip[k] = s[k]; k++; }
            chip[k] = 0;
            kprintf("[BT] radio: LMP subversion %04x (%s)\n", sub, chip);
            fwn = 0;
            if (nm) {
                char path[48] = "bt/";
                int j = 3;
                for (k = 0; nm[k]; k++) path[j++] = nm[k];
                path[j++] = '.'; path[j++] = 'h'; path[j++] = 'c'; path[j++] = 'd'; path[j] = 0;
                fwn = bt_load(path, fw, sizeof fw);
                if (fwn <= 0) { fwn = 0; kprintf("[BT] %s missing - running the radio's own firmware\n", path); }
            }
            if (fwn) {
                /* download fast: 921600 for the patch, the radio comes back at 115200 */
                uint8_t bp[6] = { 0, 0, (uint8_t)BAUD_FAST, (uint8_t)(BAUD_FAST >> 8), (uint8_t)(BAUD_FAST >> 16), (uint8_t)(BAUD_FAST >> 24) };
                cmd_send_now(0xfc18, bp, 6);
                go(ST_PREBAUD);
            }
            else go(ST_CONFIG);
        }
        break;
    case ST_PREBAUD:
        if (!cmd_done && t - st_t < 1000) return;
        if (cmd_done && !cmd_status) { spin_us(1000); uart_baud(BAUD_FAST); spin_us(5000); kprintf("[BT] patch download at %u baud\n", BAUD_FAST); }
        else { cmd_wait = 0; kprintf("[BT] patch download at 115200 baud\n"); }
        cmd_done = 0;
        cmd_send_now(0xfc2e, NULL, 0);
        go(ST_MINI);
        break;
    case ST_MINI:
        if (!cmd_done) { if (t - st_t > 1500) fail("download mode"); return; }
        cmd_done = 0; go(ST_MINI_WAIT);
        break;
    case ST_MINI_WAIT:
        if (t - st_t < 60) return;
        fwpos = 0; go(ST_FW);
        break;
    case ST_FW:
        if (cmd_wait) { if (t - st_t > 1500) { kprintf("[BT] patch: no answer at byte %d of %d (%u sends blocked)\n", fwpos, fwn, tx_fail); fail("firmware download"); } return; }
        if (fwpos + 3 > fwn) { go(ST_FW_WAIT); break; }
        {
            uint16_t op = (uint16_t)(fw[fwpos] | fw[fwpos + 1] << 8);
            int n = fw[fwpos + 2];
            if (fwpos + 3 + n > fwn) { go(ST_FW_WAIT); break; }
            cmd_send_now(op, fw + fwpos + 3, n);
            fwpos += 3 + n;
            st_t = t;
            if (op == 0xfc4e) { kprintf("[BT] firmware %s loaded (%d bytes)\n", chip, fwn); go(ST_FW_WAIT); }
        }
        break;
    case ST_FW_WAIT:
        if (t - st_t < 300) return;               /* the radio restarts with the patch, at 115200 */
        uart_baud(115200);
        cmd_wait = 0; rxn = 0;
        rx_flush();
        cmd_send_now(0x0c03, NULL, 0);
        go(ST_RESET2);
        break;
    case ST_RESET2:
        if (!cmd_done) { if (t - st_t > 1500) fail("no answer after firmware"); return; }
        cmd_done = 0;
        {
            uint8_t p[6] = { 0, 0, (uint8_t)BAUD_FAST, (uint8_t)(BAUD_FAST >> 8), (uint8_t)(BAUD_FAST >> 16), (uint8_t)(BAUD_FAST >> 24) };
            cmd_send_now(0xfc18, p, 6);
        }
        go(ST_BAUD);
        break;
    case ST_BAUD:
        if (!cmd_done) {
            if (t - st_t > 1000) { cmd_wait = 0; kprintf("[BT] staying at 115200 baud\n"); go(ST_CONFIG); }
            return;
        }
        cmd_done = 0;
        if (!cmd_status) { spin_us(1000); uart_baud(BAUD_FAST); spin_us(5000); kprintf("[BT] %u baud\n", BAUD_FAST); }
        go(ST_CONFIG);
        break;
    case ST_CONFIG: {
        cmd0(0x1009);                              /* BD_ADDR */
        cmd0(0x1005);                              /* buffer sizes */
        uint8_t ev[8] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x3f };
        cmd(0x0c01, ev, 8);                        /* every event */
        uint8_t one = 1; cmd(0x0c56, &one, 1);     /* Secure Simple Pairing */
        uint8_t im = 2; cmd(0x0c45, &im, 1);       /* inquiry with names (EIR) */
        uint8_t cod[3] = { 0x0c, 0x01, 0x00 };     /* computer, laptop */
        cmd(0x0c24, cod, 3);
        uint8_t lp[2] = { 0x05, 0x00 };            /* role switch + sniff */
        cmd(0x080f, lp, 2);
        uint8_t se = 0x02; cmd(0x0c1a, &se, 1);    /* page scan: paired pads may come back */
        le_start();                                /* v1.85: Bluetooth LE besides */
        go(ST_READY);
        break;
    }
    case ST_READY: {
        static int said;
        if (!said && qh == qt && !cmd_wait) {
            said = 1;
            char a[20]; addr_text(a, bdaddr);
            kprintf("[BT] ready: %s, address %s\n", chip, a);
        }
        if (bt_quiet(t)) break;
        le_service();
        back_watch(t);
        sw_watch(t);
        if (scanning && t > scan_end + 2000) { le_search_end(); scanning = 0; }
        {   static uint32_t ov_said;
            if (rx_overrun != ov_said && t % 1000 < 20) { ov_said = rx_overrun; kprintf("[BT] receive overruns so far: %u, headers dropped %u\n", ov_said, rx_resync); } }
        if (name_busy && t - name_t > 12000u) name_done(name_addr, NULL);     /* never for ever */
        next_name_request();
        if (keys_dirty && !cmd_wait) { keys_dirty = 0; keys_save(); }
        menu_service();
        break;
    }
    default: break;
    }
}

/* ---- the menu (it sets flags, the service acts) ------------------------------ */

static volatile int req_scan, req_pair = -1, req_forget;

/* v1.98: Bluetooth switched off in the menu while the radio runs: the search
   stops, everyone is hung up, and it listens for nobody. The radio itself keeps
   its power - after a cut it did not always come back (v1.10), and WLAN is in
   the same chip. Switched on again it listens as before. 1: off, nothing else to do */
static int bt_quiet(uint64_t t)
{
    static int quiet;
    static uint64_t last;
    if (enabled) {
        if (!quiet) return 0;
        quiet = 0;
        uint8_t se = 0x02; cmd(0x0c1a, &se, 1);          /* paired pads may come back; LE: le_service */
        kprintf("[BT] switched on\n");
        say("bereit", "ready", -1);
        return 0;
    }
    if (!quiet) {
        quiet = 1; last = 0;
        req_scan = 0; req_pair = -1; nfound = 0; pick_t = 0;
        if (scanning && !le_phase) cmd0(0x0402);         /* inquiry cancel */
        le_search_end(); scanning = 0;
        le_scan_set(0);
        uint8_t se = 0x00; cmd(0x0c1a, &se, 1);
        kprintf("[BT] switched off\n");
    }
    if (last && t - last < 1000) return 1;               /* again: one may have been just connecting */
    last = t;
    for (int i = 0; i < MAXCONN; i++) {
        conn_t *c = &conns[i];
        if (!c->used) continue;
        if (c->handle == 0xffff) {
            if (c->le) cmd0(0x200e);
            else if (c->outgoing) cmd(0x0408, c->addr, 6);
        } else if (c->le) le_hangup(c, 0x13);
        else {
            uint8_t d[3] = { (uint8_t)c->handle, (uint8_t)(c->handle >> 8), 0x13 };
            cmd(0x0406, d, 3);
        }
    }
    return 1;
}

static void menu_service(void)
{
    if (st != ST_READY) return;
    if (req_scan) {
        req_scan = 0;
        nfound = 0;
        le_search_end(); le_scan_set(0);
        uint8_t p[5] = { 0x33, 0x8b, 0x9e, 8, 0 };   /* GIAC, 8 x 1.28 s */
        cmd(0x0401, p, 5);
        scanning = 1; scan_end = now_ms() + 10240;
        kprintf("[BT] searching\n");
        say("sucht", "searching", -1);
    }
    if (req_pair >= 0) {
        int i = req_pair; req_pair = -1;
        static uint64_t pair_t;
        int busy = 0;
        for (int k = 0; k < MAXCONN; k++) if (conns[k].used && conns[k].outgoing && conns[k].handle == 0xffff) busy = 1;
        if (busy && now_ms() - pair_t < 15000) i = nfound;       /* one at a time: the first is still connecting */
        else if (busy) for (int k = 0; k < MAXCONN; k++) if (conns[k].used && conns[k].outgoing && conns[k].handle == 0xffff) conns[k].used = 0;
        pair_t = now_ms();
        if (i < nfound) {
            memcpy(pick_addr, found[i].addr, 6); pick_t = now_ms();
            if (scanning && le_phase) { le_search_end(); scanning = 0; }
            else if (scanning) { cmd0(0x0402); scanning = 0; }     /* inquiry cancel */
            if (found[i].le) {                        /* v1.85 */
                conn_t *o = NULL;
                for (int k = 0; k < MAXCONN; k++) if (conns[k].used && conns[k].le && !memcmp(conns[k].addr, found[i].addr, 6)) o = &conns[k];
                if (o && o->handle != 0xffff) say("schon verbunden", "already connected", -1);
                else if (le_connect(found[i].addr, found[i].atype, found[i].name, 1)) say("verbindet...", "connecting...", -1);
                else say("jetzt nicht: noch einmal", "not now: try again", -1);
                return;
            }
            conn_t *c = conn_new(found[i].addr);
            if (c && c->handle != 0xffff) {            /* v1.12: still connected - just pair (was: 0405 status 0b) */
                c->outgoing = 1; c->auth_retried = 0;
                auth_start(c);
                kprintf("[BT] pairing with \"%s\" (already connected)\n", c->name);
                say("verbindet...", "connecting...", -1);
            } else if (c) {
                c->outgoing = 1;
                memcpy(c->name, found[i].name, sizeof c->name);
                uint8_t p[13];
                memcpy(p, found[i].addr, 6);
                p[6] = 0x18; p[7] = 0xcc;              /* DM1..DH5 */
                p[8] = found[i].psrm; p[9] = 0;
                p[10] = (uint8_t)found[i].clkoff; p[11] = (uint8_t)((found[i].clkoff >> 8) | 0x80);
                p[12] = 1;                             /* role switch allowed */
                cmd(0x0405, p, 13);
                kprintf("[BT] pairing with \"%s\"\n", c->name);
                say("verbindet...", "connecting...", -1);
            }
        }
    }
    if (req_forget) {
        req_forget = 0;
        nkeys = 0; keys_dirty = 1;
        uint8_t p[7] = { 0, 0, 0, 0, 0, 0, 1 };      /* delete every stored key in the radio too */
        cmd(0x0c12, p, 7);
        /* v1.83 (issue #56): and those connected are let go */
        known_n = 0; pick_t = 0;
        if (le_pending()) cmd0(0x200e);
        for (int i = 0; i < MAXCONN; i++) if (conns[i].used && conns[i].handle != 0xffff) {
            uint8_t d[3] = { (uint8_t)conns[i].handle, (uint8_t)(conns[i].handle >> 8), 0x13 };
            cmd(0x0406, d, 3);
        }
        kprintf("[BT] every pairing removed\n");
        say("Kopplungen entfernt", "pairings removed", -1);
    }
}

/* text for the menu row: what Bluetooth is doing */
void bt_status(char *o, int en)
{
    const char *s;
    switch (enabled ? st : -1) {
    case -1:       s = en ? "off" : "aus"; break;
    case ST_FAIL:  s = fail_why; break;
    case ST_READY: {
        int nc = 0;
        for (int i = 0; i < MAXCONN; i++) if (conns[i].used && conns[i].handle != 0xffff && !(conns[i].le && les[i].g != G_RUN)) nc++;   /* v1.86: LE only when it is ready */
        if (nc) {
            for (int i = 0; i < MAXCONN; i++) if (conns[i].used && conns[i].handle != 0xffff && !(conns[i].le && les[i].g != G_RUN)) {
                const char *n = conns[i].name[0] ? conns[i].name : "?";
                const char *p = en ? "connected: " : "verbunden: ";
                while (*p) *o++ = *p++;
                for (int k = 0; n[k] && k < 20; k++) *o++ = n[k];
                *o = 0;
                return;
            }
        }
        s = (en ? msg_en : msg_de)[0] ? (en ? msg_en : msg_de) : (en ? "ready" : "bereit");
        break;
    }
    default: s = en ? "starting" : "startet"; break;
    }
    while (*s) *o++ = *s++;
    *o = 0;
}
int  bt_ready(void) { return st == ST_READY && enabled; }
int  bt_scanning(void) { return scanning; }
int  bt_scan_left(void) { uint64_t t = now_ms(); return scanning && scan_end > t ? (int)((scan_end - t + 999) / 1000) : 0; }
int  bt_found(void) { return nfound; }
const char *bt_found_name(int i)
{
    static char a[4][20];
    if (i < 0 || i >= nfound) return "";
    if (found[i].le && !name_ok(found[i].name)) return "Bluetooth LE";
    if (found[i].name[0]) return found[i].name;
    if (i < 4) { addr_text(a[i], found[i].addr); return a[i]; }   /* the name is still being asked */
    return "?";
}
int  bt_paired(void) { return nkeys; }
void bt_scan(void) { if (!bt_ready()) return; req_scan = 1; scanning = 1; scan_end = now_ms() + 10240; }
void bt_pair(int i) { req_pair = i; }
void bt_forget(void) { req_forget = 1; }
