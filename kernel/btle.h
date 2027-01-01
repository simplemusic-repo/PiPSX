/* btle.h -- from Pi4000: controllers that only speak Bluetooth
 * LE (Xbox Series, Xbox One with newer firmware, and others with "HID over
 * GATT"). A part of bluetooth.c, beside the classic one: the same radio, the same
 * lists, the same menu. Core 0, never blocking.
 *
 *   search    after the classic one, 4 s; and quietly in the background while a
 *             paired one is away: they do not call us, they only say "I am here"
 *   pairing   without a number ("just works"): Secure Connections, or the older
 *             way when the controller knows no other
 *   reading   GATT: the HID service, its report map (read by btpad.h, the
 *             same as over classic Bluetooth), then every report by itself
 */
#include "lecrypt.h"

enum { SM_NONE, SM_RANDOM, SM_RSP, SM_CONFIRM, SM_RAND, SM_PEERKEY, SM_CB, SM_NB, SM_EB, SM_ENC, SM_KEYS, SM_DONE };
enum { G_NONE, G_MTU, G_NAME, G_SVC, G_CHARS, G_DESCS, G_REF, G_MAP, G_READ, G_ON, G_RUN, G_DEAD };
#define LE_CHARS 24
#define LE_MTU   185
#define LE_SEEN  40                       /* in a block of flats there are dozens */
typedef struct {
    uint8_t  atype;                   /* 0 public, 1 random */
    uint8_t  tries, listed;           /* listed: connected by itself, with a key we have */
    uint64_t t0, step_t;              /* connected (or asked to be) at; the last step */
    int      cancelled;
    uint8_t  rx[LE_MTU + 4 + 64];     /* a packet that comes in pieces */
    int      rxn, rxneed;
    /* pairing; all of it as on the wire, lowest byte first */
    uint8_t  sm, sc, stale, keysize, want, got, give;
    uint8_t  preq[7], pres[7], na[16], nb[16], conf[16], priv[32], pk[64], ppk[64], dh[32], mackey[16], ltk[16], stk[16];
    uint8_t  ediv[2], rnd[8], irk[16], id[7]; int has_id;
    /* GATT */
    uint8_t  g; int mtu;
    uint16_t svc[4][2]; int nsvc, isvc;
    uint16_t at;
    struct { uint16_t decl, val, uuid, ccc, ref; uint8_t props, id, type; } ch[LE_CHARS];
    int      nch, cur, again;
    uint64_t run_t;                   /* ready since; 0: a report has come (or was missed in the log) */
    uint8_t  desc[700]; int ndesc;
} le_t;
static le_t les[MAXCONN];
static le_t *le_of(const conn_t *c) { return &les[c - conns]; }

static int le_ok, le_mtu, le_credits;           /* le_mtu 0: shares the classic buffers */
static int le_scan;                             /* 0 off, 1 in the background, 2 the search of the menu */
static int le_phase;                            /* the search is at its LE part */
static uint64_t le_scan_t;
static uint8_t le_pool[96]; static int le_pooln;   /* random numbers of the radio */
static struct { uint8_t a[6], type, used, hid, bad; uint16_t app; char name[32]; } le_seen[LE_SEEN];

static void le_rev(uint8_t *o, const uint8_t *a, int n) { for (int i = 0; i < n; i++) o[i] = a[n - 1 - i]; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* ---- the radio --------------------------------------------------------------- */

static void le_send(conn_t *c, uint16_t cid, const uint8_t *p, int n)
{
    uint8_t w[4 + 80];
    if (c->handle == 0xffff || n > 80) return;
    w[0] = (uint8_t)n; w[1] = (uint8_t)(n >> 8); w[2] = (uint8_t)cid; w[3] = (uint8_t)(cid >> 8);
    memcpy(w + 4, p, (size_t)n);
    n += 4;
    int max = le_mtu ? le_mtu : acl_mtu, *cr = le_mtu ? &le_credits : &acl_credits;
    if (max > 64) max = 64;
    if (max < 23) max = 23;
    if (*cr < (n + max - 1) / max) { kprintf("[BT] LE: no credits, packet dropped\n"); return; }
    for (int o = 0; o < n; o += max) {
        int k = n - o < max ? n - o : max;
        uint8_t b[5 + 64];
        b[0] = 0x02; b[1] = (uint8_t)c->handle; b[2] = (uint8_t)((c->handle >> 8) & 0x0f) | (o ? 0x10 : 0x00);
        b[3] = (uint8_t)k; b[4] = 0;
        memcpy(b + 5, w + o, (size_t)k);
        if (tx(b, 5 + k)) return;
        --*cr;
    }
}

static void le_scan_set(int m)
{
    if (!le_ok || m == le_scan) return;
    if (le_scan) { uint8_t p[2] = { 0, 0 }; cmd(0x200c, p, 2); }
    le_scan = m;
    le_scan_t = now_ms();
    if (!m) return;
    /* the menu's: all the time, with names; in the background: 30 ms of every 200, only listening */
    uint8_t p[7] = { m == 2, 0, 0, 0, 0, 0, 0 };
    uint16_t iv = m == 2 ? 0x60 : 0x140, win = m == 2 ? 0x60 : 0x30;
    p[1] = (uint8_t)iv; p[2] = (uint8_t)(iv >> 8); p[3] = (uint8_t)win; p[4] = (uint8_t)(win >> 8);
    cmd(0x200b, p, 7);
    uint8_t e[2] = { 1, 1 };
    cmd(0x200c, e, 2);
}

/* the start: what the radio can, and LE switched on */
static void le_start(void)
{
    le_ok = le_scan = le_phase = le_pooln = 0; le_mtu = le_credits = 0;
    uint8_t h[2] = { 1, 0 };
    cmd(0x0c6d, h, 2);                         /* LE besides classic */
    uint8_t m[8] = { 0x1f };
    cmd(0x2001, m, 8);
    cmd0(0x2002);                              /* its buffers; an answer: it has LE */
}

static conn_t *le_pending(void)
{
    for (int i = 0; i < MAXCONN; i++) if (conns[i].used && conns[i].le && conns[i].handle == 0xffff) return &conns[i];
    return NULL;
}

/* ---- the keys ------------------------------------------------------------------ */

static lkey_t *le_key(const uint8_t *a, uint8_t type)
{
    static const uint8_t no[16];
    for (int i = 0; i < nkeys; i++) if (keys[i].le && keys[i].atype == type && !memcmp(keys[i].addr, a, 6)) return &keys[i];
    if (type == 1 && (a[5] >> 6) == 1)         /* one that changes its address: is it one of ours? */
        for (int i = 0; i < nkeys; i++) if (keys[i].le && memcmp(keys[i].irk, no, 16)) {
            uint8_t k[16], r[3], h[3];
            le_rev(k, keys[i].irk, 16); le_rev(r, a + 3, 3);
            lc_ah(k, r, h);
            if (h[2] == a[0] && h[1] == a[1] && h[0] == a[2]) return &keys[i];
        }
    return NULL;
}
static void le_unkey(lkey_t *k)
{
    int i = (int)(k - keys);
    memmove(&keys[i], &keys[i + 1], sizeof keys[0] * (size_t)(nkeys - i - 1));
    nkeys--; keys_dirty = 1;
}
/* the address to know it by: the one it uses - what it calls its identity may
   be anything, and counts only when it changes the other one */
static const uint8_t *le_who(const conn_t *c, uint8_t *t)
{
    const le_t *l = le_of(c);
    if (l->has_id && l->atype == 1 && (c->addr[5] >> 6) == 1 && memcmp(l->id + 1, c->addr, 6)) { *t = l->id[0] & 1; return l->id + 1; }
    *t = l->atype;
    return c->addr;
}
static void le_keep(conn_t *c)
{
    le_t *l = le_of(c);
    uint8_t t;
    const uint8_t *a = le_who(c, &t);
    lkey_t *k = le_key(a, t);
    if (!k) {
        if (nkeys >= MAXKEY) { memmove(&keys[0], &keys[1], sizeof keys[0] * (MAXKEY - 1)); nkeys--; }
        k = &keys[nkeys++];
    }
    memset(k, 0, sizeof *k);
    memcpy(k->addr, a, 6); k->atype = t; k->le = 1; k->type = (uint8_t)(0x0e | t);
    memcpy(k->key, l->ltk, 16); memcpy(k->ediv, l->ediv, 2); memcpy(k->rnd, l->rnd, 8); memcpy(k->irk, l->irk, 16);
    memcpy(k->name, name_ok(c->name) ? c->name : "?", name_ok(c->name) ? sizeof k->name : 2);
    keys_dirty = 1;
    kprintf("[BT] LE: paired: \"%s\"%s\n", k->name, l->sc ? " (Secure Connections)" : "");
    say("gekoppelt", "paired", -1);
}

/* ---- connecting ----------------------------------------------------------------- */

static void le_hangup(conn_t *c, uint8_t why)
{
    uint8_t d[3] = { (uint8_t)c->handle, (uint8_t)(c->handle >> 8), why };
    le_of(c)->g = G_DEAD;
    if (c->handle != 0xffff) cmd(0x0406, d, 3);
}
static void le_fail(conn_t *c, const char *de, const char *en, int code)
{
    kprintf("[BT] LE: %s: %s (%02x)\n", name_ok(c->name) ? c->name : "controller", en, code & 0xff);
    say(de, en, code);
    le_hangup(c, 0x13);
}

static void le_page(conn_t *c)                         /* LE create connection */
{
    le_t *l = le_of(c);
    uint8_t p[25] = { 0x60, 0, 0x30, 0, 0, l->atype };
    le_scan_set(0);                                    /* not both at once */
    memcpy(p + 6, c->addr, 6);
    p[12] = 0;                                         /* our own address: the radio's */
    p[13] = 6; p[15] = 9;                              /* 7.5 to 11.25 ms from report to report: what Xbox controllers get on (v1.87) */
    p[17] = 0; p[19] = 0x90; p[20] = 1;                /* 4 s without a word: gone */
    cmd(0x200d, p, 25);
    l->t0 = l->step_t = now_ms(); l->cancelled = 0;
    if (le_pooln < (int)sizeof le_pool) for (int i = le_pooln / 8; i < (int)sizeof le_pool / 8; i++) cmd0(0x2018);
}
static int le_connect(const uint8_t *a, uint8_t type, const char *name, int outgoing)
{
    if (!le_ok || le_pending()) return 0;
    for (int i = 0; i < MAXCONN; i++) if (conns[i].used && !memcmp(conns[i].addr, a, 6)) return 0;
    for (int i = 0; i < MAXCONN; i++) if (!conns[i].used) {
        conn_t *c = &conns[i];
        memset(c, 0, sizeof *c); memset(&les[i], 0, sizeof les[i]);
        c->used = 1; c->le = 1; c->handle = 0xffff; c->outgoing = outgoing;
        memcpy(c->addr, a, 6);
        if (name) memcpy(c->name, name, sizeof c->name);
        les[i].atype = type; les[i].listed = !outgoing;
        le_page(c);
        return 1;
    }
    return 0;
}

/* ---- pairing ---------------------------------------------------------------------- */

static void sm_send(conn_t *c, uint8_t code, const uint8_t *p, int n)
{
    uint8_t b[66];
    b[0] = code; memcpy(b + 1, p, (size_t)n);
    le_send(c, 6, b, n + 1);
    le_of(c)->step_t = now_ms();
}
static void sm_refuse(conn_t *c, uint8_t why)
{
    sm_send(c, 0x05, &why, 1);
    le_fail(c, "Koppeln fehlgeschlagen", "pairing failed", why);
}
static void le_encrypt(conn_t *c, const uint8_t *rnd, const uint8_t *ediv, const uint8_t *k)
{
    uint8_t p[28];
    memset(p, 0, sizeof p);
    p[0] = (uint8_t)c->handle; p[1] = (uint8_t)(c->handle >> 8);
    if (rnd) { memcpy(p + 2, rnd, 8); memcpy(p + 10, ediv, 2); }
    memcpy(p + 12, k, 16);
    cmd(0x2019, p, 28);
    le_of(c)->sm = SM_ENC; le_of(c)->step_t = now_ms();
}
static void le_random(uint8_t *o, int n) { le_pooln -= n; memcpy(o, le_pool + le_pooln, (size_t)n); memset(le_pool + le_pooln, 0, (size_t)n); }

static void sm_begin(conn_t *c)
{
    le_t *l = le_of(c);
    if (le_pooln < 90) { l->sm = SM_RANDOM; l->step_t = now_ms(); return; }       /* le_service() comes back to it */
    le_random(l->na, 16); le_random(l->priv, 32);
    /* no keys, no screen; bonding and Secure Connections; keys and identity of
       both sides. v1.87 (issue #60): ours too - without it an Xbox controller
       takes the pairing for half done: it is connected, but blinks on, sends
       nothing, and after 150 seconds hangs up and forgets us. */
    static const uint8_t rq[7] = { 0x01, 0x03, 0x00, 0x09, 16, 0x03, 0x03 };
    memcpy(l->preq, rq, 7);
    l->sm = SM_RSP; l->stale = 0;
    kprintf("[BT] LE: pairing with \"%s\"\n", c->name);
    sm_send(c, 0x01, l->preq + 1, 6);
}
static void sm_addr(const conn_t *c, uint8_t us[7], uint8_t them[7])      /* highest byte first */
{
    us[0] = 0; le_rev(us + 1, bdaddr, 6);
    them[0] = les[c - conns].atype; le_rev(them + 1, c->addr, 6);
}
/* the older way: c1 with a key of zeros */
static void sm_c1(conn_t *c, const uint8_t *r, uint8_t *out)
{
    le_t *l = le_of(c);
    uint8_t z[16] = { 0 }, rr[16], a[7], b[7], us[7], them[7], o[16];
    le_rev(rr, r, 16); le_rev(a, l->pres, 7); le_rev(b, l->preq, 7); sm_addr(c, us, them);
    lc_c1(z, rr, a, b, 0, us + 1, them[0], them + 1, o);
    le_rev(out, o, 16);
}
static void le_ready(conn_t *c);
static void sm_keys_done(conn_t *c)
{
    le_t *l = le_of(c);
    if (l->give & 1) {                                   /* ours: nobody will ever ask for it, but it was promised */
        uint8_t k[16], e[10];
        le_random(k, 16); le_random(e, 10);
        sm_send(c, 0x06, k, 16); sm_send(c, 0x07, e, 10);
    }
    if (l->give & 2) {                                   /* who we are: the radio's own address, which never changes */
        uint8_t k[16], a[7];
        le_random(k, 16); a[0] = 0; memcpy(a + 1, bdaddr, 6);
        sm_send(c, 0x08, k, 16); sm_send(c, 0x09, a, 7);
        kprintf("[BT] LE: our identity sent\n");
    }
    l->give = 0;
    l->sm = SM_DONE;
    if (l->sc || (l->got & 1)) le_keep(c);
    else { kprintf("[BT] LE: the controller gave no key - it has to be paired again next time\n"); say("gekoppelt", "paired", -1); }
    memset(l->priv, 0, 32); memset(l->dh, 0, 32);
    le_ready(c);
}
static void sm_in(conn_t *c, const uint8_t *p, int n)
{
    static const uint8_t len[15] = { 0, 7, 7, 17, 17, 2, 17, 11, 17, 8, 17, 2, 65, 17, 2 };
    le_t *l = le_of(c);
    if (n < 1 || p[0] > 14 || n < len[p[0]] || !p[0]) return;
    uint8_t t[32], u[32], v[32], w[32], a1[7], a2[7], na[16], nb[16], z[16] = { 0 };
    if (l->g == G_DEAD) return;
    switch (p[0]) {
    case 0x0b: return;                                   /* "secure this, please": it is under way */
    case 0x05:
        le_fail(c, "Koppeln abgelehnt", "pairing refused", p[1]);
        return;
    case 0x02:
        if (l->sm != SM_RSP) return;
        memcpy(l->pres, p, 7);
        l->sc = (p[3] & 0x08) != 0;
        l->keysize = p[4] < 16 ? p[4] : 16;
        if (l->keysize < 7) { sm_refuse(c, 0x06); return; }
        l->give = p[5] & (l->sc ? 0x02 : 0x03);
        l->want = p[6] & (l->sc ? 0x02 : 0x03);
        kprintf("[BT] LE: %s, keys %02x/%02x\n", l->sc ? "Secure Connections" : "the older way of pairing", p[5], p[6]);
        if (l->sc) {
            uint8_t pb[64];
            le_rev(t, l->priv, 32);
            if (!lc_public(t, u, v)) { sm_refuse(c, 0x08); return; }
            le_rev(pb, u, 32); le_rev(pb + 32, v, 32);
            memcpy(l->pk, pb, 64);
            l->sm = SM_PEERKEY;
            sm_send(c, 0x0c, pb, 64);
        } else {
            sm_c1(c, l->na, t);
            l->sm = SM_CONFIRM;
            sm_send(c, 0x03, t, 16);
        }
        return;
    case 0x0c:
        if (l->sm != SM_PEERKEY) return;
        memcpy(l->ppk, p + 1, 64);
        if (!memcmp(l->ppk, l->pk, 32)) { sm_refuse(c, 0x08); return; }      /* our own back: somebody plays mirror */
        le_rev(t, l->priv, 32); le_rev(u, l->ppk, 32); le_rev(v, l->ppk + 32, 32);
        if (!lc_times(t, u, v, l->dh, w)) { sm_refuse(c, 0x08); return; }
        l->sm = SM_CB; l->step_t = now_ms();
        return;
    case 0x03:
        if (l->sm != SM_CONFIRM && l->sm != SM_CB) return;
        memcpy(l->conf, p + 1, 16);
        l->sm = l->sm == SM_CB ? SM_NB : SM_RAND;
        sm_send(c, 0x04, l->na, 16);
        return;
    case 0x04:
        if (l->sm == SM_RAND) {
            sm_c1(c, p + 1, t);
            if (memcmp(t, l->conf, 16)) { sm_refuse(c, 0x04); return; }
            le_rev(nb, p + 1, 16); le_rev(na, l->na, 16);
            lc_s1(z, nb, na, u);
            le_rev(l->stk, u, 16);
            for (int i = l->keysize; i < 16; i++) l->stk[i] = 0;
            le_encrypt(c, NULL, NULL, l->stk);
        } else if (l->sm == SM_NB) {
            memcpy(l->nb, p + 1, 16);
            le_rev(na, l->na, 16); le_rev(nb, l->nb, 16);
            le_rev(u, l->ppk, 32); le_rev(v, l->pk, 32);
            lc_f4(u, v, nb, 0, t); le_rev(w, t, 16);
            if (memcmp(w, l->conf, 16)) { sm_refuse(c, 0x04); return; }
            sm_addr(c, a1, a2);
            lc_f5(l->dh, na, nb, a1, a2, l->mackey, t);
            le_rev(l->ltk, t, 16);
            for (int i = l->keysize; i < 16; i++) l->ltk[i] = 0;
            uint8_t io[3] = { l->preq[3], l->preq[2], l->preq[1] };
            lc_f6(l->mackey, na, nb, z, io, a1, a2, t); le_rev(u, t, 16);
            l->sm = SM_EB;
            sm_send(c, 0x0d, u, 16);
        }
        return;
    case 0x0d: {
        if (l->sm != SM_EB) return;
        uint8_t io[3] = { l->pres[3], l->pres[2], l->pres[1] };
        le_rev(na, l->na, 16); le_rev(nb, l->nb, 16); sm_addr(c, a1, a2);
        lc_f6(l->mackey, nb, na, z, io, a2, a1, t); le_rev(u, t, 16);
        if (memcmp(u, p + 1, 16)) { sm_refuse(c, 0x0b); return; }
        le_encrypt(c, NULL, NULL, l->ltk);
        return;
    }
    case 0x06: if (l->sm == SM_KEYS && !l->sc) memcpy(l->ltk, p + 1, 16); break;
    case 0x07: if (l->sm == SM_KEYS && !l->sc) { memcpy(l->ediv, p + 1, 2); memcpy(l->rnd, p + 3, 8); l->got |= 1; } break;
    case 0x08: if (l->sm == SM_KEYS) memcpy(l->irk, p + 1, 16); break;
    case 0x09: if (l->sm == SM_KEYS) { memcpy(l->id, p + 1, 7); l->has_id = 1; l->got |= 2; } break;
    default: return;
    }
    if (l->sm == SM_KEYS) { l->step_t = now_ms(); if ((l->got & l->want) == l->want) sm_keys_done(c); }
}

static void le_secure(conn_t *c)                          /* just connected */
{
    le_t *l = le_of(c);
    lkey_t *k = le_key(c->addr, l->atype);
    l->mtu = 23; l->t0 = l->step_t = now_ms();
    if (k && c->outgoing) sm_begin(c);                    /* v1.87: picked in the search: its button has wiped the key we have */
    else if (k) {
        if (name_ok(k->name) && !name_ok(c->name)) memcpy(c->name, k->name, sizeof c->name);
        l->stale = 1;                                     /* until it has proved to be good */
        le_encrypt(c, k->rnd, k->ediv, k->key);
    } else if (c->outgoing) sm_begin(c);
    else le_hangup(c, 0x13);
}
static void le_encrypted(conn_t *c, uint8_t status, uint8_t on)
{
    le_t *l = le_of(c);
    if (l->sm != SM_ENC) return;
    if (!status && on) {
        c->encrypted = 1; l->step_t = now_ms();
        if (l->stale) { l->stale = 0; l->sm = SM_DONE; le_ready(c); }
        else { l->sm = SM_KEYS; l->got = 0; if (!l->want) sm_keys_done(c); }
        return;
    }
    if (l->stale) {                                       /* it has forgotten us: paired with something else since */
        lkey_t *k = le_key(c->addr, l->atype);
        kprintf("[BT] LE: old key refused (%02x)\n", status);
        if (k) le_unkey(k);
        if (c->outgoing) { say("koppelt neu...", "pairing anew...", -1); sm_begin(c); return; }
        say("nicht gekoppelt: erst suchen", "not paired: search first", -1);
        le_hangup(c, 0x13);
        return;
    }
    le_fail(c, "Verschluesselung fehlgeschlagen", "encryption failed", status);
}

/* ---- GATT: finding the controller's reports ------------------------------------------ */

static void at_send(conn_t *c, const uint8_t *p, int n) { le_send(c, 4, p, n); le_of(c)->step_t = now_ms(); }
static void at_range(conn_t *c, uint8_t op, uint16_t s, uint16_t e, uint16_t uuid)
{
    uint8_t b[7] = { op, (uint8_t)s, (uint8_t)(s >> 8), (uint8_t)e, (uint8_t)(e >> 8), (uint8_t)uuid, (uint8_t)(uuid >> 8) };
    at_send(c, b, uuid ? 7 : 5);
}
static void at_read(conn_t *c, uint16_t h, int off)
{
    uint8_t b[5] = { off ? 0x0c : 0x0a, (uint8_t)h, (uint8_t)(h >> 8), (uint8_t)off, (uint8_t)(off >> 8) };
    at_send(c, b, off ? 5 : 3);
}
static int le_char(const le_t *l, int from, uint16_t uuid) { for (int i = from; i < l->nch; i++) if (l->ch[i].uuid == uuid) return i; return -1; }

static void g_service(conn_t *c)                          /* the next HID service */
{
    le_t *l = le_of(c);
    if (l->isvc >= l->nsvc) { le_fail(c, "kein Controller", "no controller", -1); return; }
    l->nch = 0; l->ndesc = 0; l->g = G_CHARS; l->at = l->svc[l->isvc][0];
    at_range(c, 0x08, l->at, l->svc[l->isvc][1], 0x2803);
}
static void g_descs(conn_t *c)
{
    le_t *l = le_of(c);
    if (le_char(l, 0, 0x2a4b) < 0) { l->isvc++; g_service(c); return; }     /* no report map */
    l->g = G_DESCS; l->at = l->svc[l->isvc][0];
    at_range(c, 0x04, l->at, l->svc[l->isvc][1], 0);
}
static void g_refs(conn_t *c)
{
    le_t *l = le_of(c);
    for (; l->cur < l->nch; l->cur++) if (l->ch[l->cur].uuid == 0x2a4d && l->ch[l->cur].ref) { l->g = G_REF; at_read(c, l->ch[l->cur].ref, 0); return; }
    int i = le_char(l, 0, 0x2a4b);
    if (i < 0) { l->isvc++; g_service(c); return; }
    l->g = G_MAP; l->ndesc = 0;
    at_read(c, l->ch[i].val, 0);
}
static void g_switch(conn_t *c);
static void g_map(conn_t *c)
{
    le_t *l = le_of(c);
    for (int i = 0; i < l->ndesc; i += 32) {              /* for the log, as over classic Bluetooth */
        char t[72]; int k = 0;
        for (int j = i; j < l->ndesc && j < i + 32; j++) { t[k++] = "0123456789abcdef"[l->desc[j] >> 4]; t[k++] = "0123456789abcdef"[l->desc[j] & 15]; }
        t[k] = 0;
        kprintf("[BT] descriptor %s\n", t);
    }
    int nin = c->name[0] == '8' && (c->name[1] | 32) == 'b';
    if (!btp_parse(&c->bp, l->desc, (unsigned)l->ndesc, nin)) { c->bp.ok = 0; l->isvc++; g_service(c); return; }
    kprintf("[BT] LE: %s: %d buttons, %s\n", c->name, c->bp.nb, c->bp.ok == 2 ? "laid out as a PS4 controller's" : "read as it says");
    int own = 0;                                          /* its buttons' report did not say its number: the map does */
    for (int i = 0; i < l->nch; i++) if (l->ch[i].uuid == 0x2a4d && l->ch[i].type == 1 && l->ch[i].id == c->bp.x.id) own = 1;
    for (int i = 0; i < l->nch && !own; i++) if (l->ch[i].uuid == 0x2a4d && l->ch[i].type == 1 && !l->ch[i].id && l->ch[i].ccc) { l->ch[i].id = c->bp.x.id; own = 1; }
    l->g = G_ON; l->cur = 0; l->again = 0;
}
/* v1.86 (issue #60): every input report is read once before it shall come by
   itself. A real Xbox controller says yes to the second without the first,
   and then never sends one: connected in the menu, dead in every game. */
static void g_on(conn_t *c)
{
    le_t *l = le_of(c);
    for (; l->cur < l->nch; l->cur++) if (l->ch[l->cur].uuid == 0x2a4d && l->ch[l->cur].type == 1 && (l->ch[l->cur].props & 0x30)) {
        if (!l->ch[l->cur].ccc) { kprintf("[BT] LE: report %02x has no switch\n", l->ch[l->cur].id); continue; }
        if (!(l->ch[l->cur].props & 2)) break;
        l->g = G_READ;
        at_read(c, l->ch[l->cur].val, 0);
        return;
    }
    g_switch(c);
}
static void g_switch(conn_t *c)
{
    le_t *l = le_of(c);
    for (; l->cur < l->nch; l->cur++) if (l->ch[l->cur].uuid == 0x2a4d && l->ch[l->cur].type == 1 && (l->ch[l->cur].props & 0x30) && l->ch[l->cur].ccc) {
        l->g = G_ON;
        uint16_t h = l->ch[l->cur].ccc;
        uint8_t b[5] = { 0x12, (uint8_t)h, (uint8_t)(h >> 8), (uint8_t)(l->ch[l->cur].props & 0x10 ? 1 : 2), 0 };     /* or the kind that wants an answer */
        at_send(c, b, 5);
        return;
    }
    l->g = G_RUN; c->ask = 3; c->hello = 1; l->run_t = now_ms();
    uint8_t t;
    lkey_t *key = le_key(c->addr, l->atype);
    if (!key) { const uint8_t *a = le_who(c, &t); key = le_key(a, t); }
    if (key) key->hung = 0;
    kprintf("[BT] LE: %s: ready\n", c->name);
    say("Controller bereit", "controller ready", -1);
}
static void le_ready(conn_t *c)                           /* encrypted: now it answers */
{
    le_t *l = le_of(c);
    uint8_t b[3] = { 0x02, LE_MTU & 255, LE_MTU >> 8 };
    l->g = G_MTU;
    at_send(c, b, 3);
}
static void g_find(conn_t *c)
{
    le_t *l = le_of(c);
    uint8_t b[9] = { 0x06, (uint8_t)l->at, (uint8_t)(l->at >> 8), 0xff, 0xff, 0x00, 0x28, 0x12, 0x18 };
    l->g = G_SVC;
    at_send(c, b, 9);
}
static void le_named(conn_t *c, const uint8_t *p, int n)
{
    if (name_ok(c->name) && n < (int)strlen(c->name)) return;            /* cut short */
    if (n > 31) n = 31;
    char s[32] = { 0 };
    for (int i = 0; i < n && p[i]; i++) s[i] = p[i] < 32 ? ' ' : (char)p[i];
    if (!name_ok(s) || !strcmp(s, c->name)) return;
    memcpy(c->name, s, sizeof c->name);
    kprintf("[BT] name: \"%s\"\n", s);
    uint8_t t;
    const uint8_t *a = le_who(c, &t);
    lkey_t *k = le_key(a, t);
    if (k && strcmp(k->name, s)) { memcpy(k->name, s, sizeof k->name); keys_dirty = 1; }
}

static void le_report(conn_t *c, const uint8_t *p, int n)
{
    le_t *l = le_of(c);
    if (n < 3 || l->g < G_READ || l->g == G_DEAD) return;
    uint16_t h = le16(p + 1);
    for (int i = 0; i < l->nch; i++) if (l->ch[i].uuid == 0x2a4d && l->ch[i].val == h) {
        const uint8_t *d = p + 3; int m = n - 3;
        uint8_t id = l->ch[i].id;
        if (c->reports++ < 3) {
            char t[64]; int k = 0;
            for (int j = 0; j < m && j < 20; j++) { t[k++] = hexd[d[j] >> 4]; t[k++] = hexd[d[j] & 15]; t[k++] = ' '; }
            t[k] = 0;
            kprintf("[BT] %s: report %02x, %d bytes: %s\n", c->name, id, m, t);
        }
        pad_cur = c;
        if (c->bp.ok == 2 && id == 1) { pad_ds4(c, d, m); return; }
        pad_described(c, id, d, m);
        return;
    }
}

static void at_in(conn_t *c, const uint8_t *p, int n)
{
    le_t *l = le_of(c);
    if (n < 1) return;
    uint8_t op = p[0];
    if (op == 0x1b) { le_report(c, p, n); return; }
    if (op == 0x1d) { uint8_t b = 0x1e; le_report(c, p, n); le_send(c, 4, &b, 1); return; }
    if (op == 0x02) { uint8_t b[3] = { 0x03, LE_MTU & 255, LE_MTU >> 8 }; le_send(c, 4, b, 3); return; }
    if (!(op & 1) && op <= 0x18) {                         /* it asks us something: we have nothing */
        uint8_t b[5] = { 0x01, op, n > 1 ? p[1] : 0, n > 2 ? p[2] : 0, 0x0a };
        le_send(c, 4, b, 5);
        return;
    }
    if (l->g == G_DEAD || l->g == G_NONE || l->g == G_RUN) return;
    int err = op == 0x01 ? (n > 4 ? p[4] : 0x0e) : 0;
    uint16_t end = l->isvc < l->nsvc ? l->svc[l->isvc][1] : 0xffff;
    l->step_t = now_ms();
    switch (l->g) {
    case G_MTU:
        if (op == 0x03 && n >= 3) { int m = le16(p + 1); l->mtu = m < 23 ? 23 : m > LE_MTU ? LE_MTU : m; }
        else if (!err) return;
        l->g = G_NAME;
        at_range(c, 0x08, 1, 0xffff, 0x2a00);
        return;
    case G_NAME:
        if (op == 0x09 && n > 4) { int k = p[1] - 2; if (k > n - 4) k = n - 4; le_named(c, p + 4, k); }
        else if (!err) return;
        l->nsvc = l->isvc = 0; l->at = 1;
        g_find(c);
        return;
    case G_SVC:
        if (op == 0x07 && n >= 5) {
            uint16_t last = 0;
            for (int i = 1; i + 4 <= n; i += 4) { last = le16(p + i + 2); if (l->nsvc < 4) { l->svc[l->nsvc][0] = le16(p + i); l->svc[l->nsvc++][1] = last; } }
            if (last != 0xffff && last >= l->at && l->nsvc < 4) { l->at = (uint16_t)(last + 1); g_find(c); return; }
        } else if (!err) return;
        l->isvc = 0;
        g_service(c);
        return;
    case G_CHARS:
        if (op == 0x09 && n >= 2 && p[1] >= 7) {
            uint16_t last = 0;
            for (int i = 2; i + p[1] <= n; i += p[1]) {
                last = le16(p + i);
                if (l->nch < LE_CHARS) {
                    memset(&l->ch[l->nch], 0, sizeof l->ch[0]);
                    l->ch[l->nch].decl = last; l->ch[l->nch].props = p[i + 2]; l->ch[l->nch].val = le16(p + i + 3);
                    l->ch[l->nch].uuid = p[1] == 7 ? le16(p + i + 5) : 0;
                    l->ch[l->nch++].type = 1;                       /* input, unless it says otherwise */
                }
            }
            if (last >= l->at && last < end && l->nch < LE_CHARS) { l->at = (uint16_t)(last + 1); at_range(c, 0x08, l->at, end, 0x2803); return; }
        } else if (!err) return;
        g_descs(c);
        return;
    case G_DESCS:
        if (op == 0x05 && n >= 6) {
            int w = p[1] == 1 ? 4 : 18; uint16_t last = 0;
            for (int i = 2; i + w <= n; i += w) {
                last = le16(p + i);
                uint16_t u = w == 4 ? le16(p + i + 2) : 0;
                int j = l->nch - 1;
                while (j >= 0 && l->ch[j].val >= last) j--;
                if (j < 0) continue;
                if (u == 0x2902) l->ch[j].ccc = last;
                if (u == 0x2908) l->ch[j].ref = last;
            }
            if (last >= l->at && last < end) { l->at = (uint16_t)(last + 1); at_range(c, 0x04, l->at, end, 0); return; }
        } else if (!err) return;
        l->cur = 0;
        g_refs(c);
        return;
    case G_REF:
        if (op == 0x0b && n >= 3) { l->ch[l->cur].id = p[1]; l->ch[l->cur].type = p[2]; }
        else if (!err) return;
        l->cur++;
        g_refs(c);
        return;
    case G_MAP:
        if ((op == 0x0b || op == 0x0d) && n >= 1) {
            int k = n - 1, room = (int)sizeof l->desc - l->ndesc;
            memcpy(l->desc + l->ndesc, p + 1, (size_t)(k < room ? k : room));
            l->ndesc += k < room ? k : room;
            int i = le_char(l, 0, 0x2a4b);
            if (k == l->mtu - 1 && k < room && i >= 0) { at_read(c, l->ch[i].val, l->ndesc); return; }
        } else if (!err) return;
        g_map(c);
        if (l->g == G_ON) g_on(c);
        return;
    case G_READ:
        if (op != 0x0b && !err) return;
        if (!err && n == 1 && !l->again) { l->again = 1; at_read(c, l->ch[l->cur].val, 0); return; }      /* empty: once more */
        kprintf("[BT] LE: report %02x read: %d bytes, error %02x\n", l->ch[l->cur].id, err ? 0 : n - 1, err);
        l->again = 0;
        g_switch(c);
        return;
    case G_ON:
        if (op != 0x13 && !err) return;
        if (err) kprintf("[BT] LE: report %02x does not come by itself (%02x)\n", l->ch[l->cur].id, err);
        else kprintf("[BT] LE: report %02x comes by itself\n", l->ch[l->cur].id);
        l->cur++;
        g_on(c);
        return;
    }
}

/* ---- packets and events ------------------------------------------------------------- */

static void le_packet(conn_t *c, const uint8_t *p, int n)       /* a whole one: length, channel, data */
{
    uint16_t cid = le16(p + 2);
    p += 4; n -= 4;
    if (cid == 4) at_in(c, p, n);
    else if (cid == 6) sm_in(c, p, n);
    else if (cid == 5 && n >= 4) {
        if (p[0] == 0x12 && n >= 12) {                          /* it wants another rhythm */
            uint16_t lo = le16(p + 4), hi = le16(p + 6), lat = le16(p + 8), to = le16(p + 10);
            int good = lo >= 6 && lo <= hi && hi <= 3200 && lat < 500 && to >= 10 && to <= 3200;
            uint8_t b[6] = { 0x13, p[1], 2, 0, (uint8_t)!good, 0 };
            le_send(c, 5, b, 6);
            if (!good) return;
            uint8_t u[14] = { (uint8_t)c->handle, (uint8_t)(c->handle >> 8) };
            memcpy(u + 2, p + 4, 8);
            cmd(0x2013, u, 14);
            kprintf("[BT] LE: a report every %u.%u to %u.%u ms\n", lo * 5u / 4u, (lo * 125u % 100u) / 10u, hi * 5u / 4u, (hi * 125u % 100u) / 10u);
        } else if (p[0] == 0x14 || p[0] == 0x17) { uint8_t b[6] = { 0x01, p[1], 2, 0, 0, 0 }; le_send(c, 5, b, 6); }
    }
}
static void le_acl(conn_t *c, const uint8_t *a, int n)
{
    le_t *l = le_of(c);
    int k = n - 4;
    a += 4;
    if (((a[-3] >> 4) & 3) != 1) { l->rxn = 0; l->rxneed = k >= 2 ? 4 + le16(a) : 4; }     /* a new one */
    else if (!l->rxneed) return;
    if (k <= 0 || l->rxn + k > (int)sizeof l->rx || l->rxneed > (int)sizeof l->rx) { l->rxneed = 0; return; }
    memcpy(l->rx + l->rxn, a, (size_t)k); l->rxn += k;
    if (l->rxn >= 2) l->rxneed = 4 + le16(l->rx);
    if (l->rxn >= 4 && l->rxn >= l->rxneed) { int m = l->rxneed; l->rxneed = 0; le_packet(c, l->rx, m); }
}

/* somebody says "I am here" */
static void le_here(uint8_t ev, uint8_t type, const uint8_t *a, const uint8_t *d, int n)
{
    type &= 1;
    lkey_t *k = ev <= 1 ? le_key(a, type) : NULL;
    if (le_scan == 1) {
        if (k && !le_pending() && le_connect(a, type, k->name, 0)) kprintf("[BT] LE: \"%s\" is back\n", k->name);
        return;
    }
    if (!le_phase) return;
    int i = 0;
    while (i < LE_SEEN && (!le_seen[i].used || memcmp(le_seen[i].a, a, 6))) i++;
    if (i == LE_SEEN) {
        static int turn;
        i = 0;
        while (i < LE_SEEN && le_seen[i].used) i++;
        if (i == LE_SEEN) {                                     /* full: one that is no controller makes room */
            for (int j = 0; j < LE_SEEN && i == LE_SEEN; j++) { turn = (turn + 1) % LE_SEEN; if (!le_seen[turn].hid && !le_seen[turn].app) i = turn; }
            if (i == LE_SEEN) return;
        }
        memset(&le_seen[i], 0, sizeof le_seen[i]);
        le_seen[i].used = 1; le_seen[i].type = type; memcpy(le_seen[i].a, a, 6);
    }
    if (ev == 2 || ev == 3) le_seen[i].bad = 1;                 /* only talks */
    for (int o = 0; o + 1 < n && d[o]; o += 1 + d[o]) {
        int m = d[o] - 1; const uint8_t *q = d + o + 2;
        if (o + 1 + d[o] > n) break;
        uint8_t t = d[o + 1];
        if (t == 0x02 || t == 0x03) { for (int j = 0; j + 1 < m; j += 2) if (le16(q + j) == 0x1812) le_seen[i].hid = 1; }
        else if (t == 0x19 && m >= 2) le_seen[i].app = le16(q);
        else if ((t == 0x08 || t == 0x09) && m > 0 && (t == 9 || !le_seen[i].name[0])) {
            if (m > 31) m = 31;
            memcpy(le_seen[i].name, q, (size_t)m); le_seen[i].name[m] = 0;
        }
    }
    uint16_t app = le_seen[i].app;
    int pad = app == 0x03c3 || app == 0x03c4 || (le_seen[i].hid && (app == 0 || app == 0x03c0));    /* not a keyboard, not a mouse */
    if (!pad || le_seen[i].bad) return;
    found_t *f = NULL;
    for (int j = 0; j < nfound; j++) if (!memcmp(found[j].addr, a, 6)) f = &found[j];
    if (f && !f->le) return;                                    /* it was found the classic way: that one */
    if (!f) {
        if (nfound >= MAXDEV) return;
        f = &found[nfound++];
        memset(f, 0, sizeof *f);
        memcpy(f->addr, a, 6); f->le = 1; f->atype = type;
        char t[20]; addr_text(t, a);
        kprintf("[BT] LE: found %s, appearance %04x\n", t, app);
    }
    if (le_seen[i].name[0]) memcpy(f->name, le_seen[i].name, sizeof f->name);
}

static void le_meta(const uint8_t *p, int n)
{
    if (n < 1) return;
    if (p[0] == 0x02) {                                         /* advertising reports */
        const uint8_t *q = p + 2, *e = p + n;
        for (int i = 0; i < (n > 1 ? p[1] : 0) && q + 9 <= e; i++) {
            int l = q[8];
            if (q + 10 + l > e) break;
            le_here(q[0], q[1], q + 2, q + 9, l);
            q += 10 + l;
        }
        return;
    }
    if (p[0] == 0x01 && n >= 19) {                              /* connected, or not */
        conn_t *c = le_pending();
        uint16_t h = le16(p + 2) & 0x0fff;
        if (!c) {
            if (!p[1]) { uint8_t d[3] = { (uint8_t)h, (uint8_t)(h >> 8), 0x13 }; cmd(0x0406, d, 3); }
            return;
        }
        if (p[1]) {
            int own = c->outgoing;
            kprintf("[BT] LE: \"%s\": not connected (%02x)\n", c->name, p[1]);
            c->used = 0;
            if (own) say("Verbindung fehlgeschlagen", "connection failed", p[1]);
            return;
        }
        c->handle = h;
        kprintf("[BT] LE: \"%s\" connected, every %u.%02u ms\n", c->name, le16(p + 12) * 5u / 4u, le16(p + 12) * 125u % 100u);
        say(c->outgoing ? "verbunden, koppelt..." : "verbunden", c->outgoing ? "connected, pairing..." : "connected", -1);
        le_secure(c);
    }
}
/* gone. 1: it is tried again at once, the place stays taken */
static int le_gone(conn_t *c, uint8_t why)
{
    le_t *l = le_of(c);
    if (why == 0x3e && enabled && c->outgoing && l->tries < 3 && l->g == G_NONE) {      /* the first packets got lost: usual with LE */
        l->tries++; c->handle = 0xffff; l->sm = SM_NONE; l->rxneed = 0;
        kprintf("[BT] LE: once more\n");
        le_page(c);
        return 1;
    }
    if (l->sm == SM_ENC && l->stale && (why == 0x05 || why == 0x06 || why == 0x3d)) {
        lkey_t *k = le_key(c->addr, l->atype);
        if (k) le_unkey(k);
        say("nicht gekoppelt: erst suchen", "not paired: search first", -1);
    } else if (!c->outgoing && l->g != G_RUN && l->g != G_DEAD && c->handle != 0xffff && (why == 0x05 || why == 0x06 || why == 0x13)) {
        /* v1.87: it calls, and hangs up before it is ready. Twice in a row: it does not know the key any more */
        lkey_t *k = le_key(c->addr, l->atype);
        if (k && ++k->hung >= 2) {
            kprintf("[BT] LE: %s hangs up each time: has to be paired again\n", c->name);
            le_unkey(k);
            say("neu koppeln: erst suchen", "pair it again: search first", -1);
        }
    }
    return 0;
}

/* ---- every round -------------------------------------------------------------------- */

static void le_search(void)                                     /* the classic part is over */
{
    memset(le_seen, 0, sizeof le_seen);
    le_phase = 1; scanning = 1; scan_end = now_ms() + 4000;
    le_scan_set(0); le_scan_set(2);
}
static void le_search_end(void)
{
    if (!le_phase) return;
    le_phase = 0;
    le_scan_set(0);
    for (int i = 0; i < nfound; i++) if (found[i].le && !found[i].name[0]) memcpy(found[i].name, "?", 2);
}
static void le_service(void)
{
    if (!le_ok) return;
    uint64_t t = now_ms();
    if (le_phase && t > scan_end) {
        le_search_end();
        scanning = 0;
        kprintf("[BT] search done: %d device(s)\n", nfound);
        say(nfound ? "Suche fertig" : "nichts gefunden", nfound ? "search done" : "nothing found", -1);
        next_name_request();
    }
    int busy = 0, away = 0;
    for (int i = 0; i < MAXCONN; i++) {
        conn_t *c = &conns[i]; le_t *l = &les[i];
        if (!c->used) continue;
        if (c->handle == 0xffff) busy = 1;
        if (!c->le) continue;
        if (c->handle == 0xffff) {
            if (!l->cancelled && t - l->t0 > (c->outgoing ? 12000u : 5000u)) { l->cancelled = 1; l->step_t = t; cmd0(0x200e); }
            else if (l->cancelled && t - l->step_t > 3000u) c->used = 0;
            continue;
        }
        if (l->g == G_DEAD) { if (t - l->step_t > 5000u) { l->step_t = t; le_hangup(c, 0x13); } continue; }
        if (l->sm == SM_RANDOM && le_pooln >= 90) { sm_begin(c); continue; }
        if (l->g == G_RUN) {                              /* for the log: ready, and not a word from it */
            if (l->run_t && (c->reports || t - l->run_t > 15000u)) { if (!c->reports) kprintf("[BT] LE: %s: no report in 15 seconds\n", c->name); l->run_t = 0; }
            continue;
        }
        if (l->sm == SM_KEYS && t - l->step_t > 2000u) { sm_keys_done(c); continue; }        /* not everything promised came */
        if (t - l->step_t > (l->sm != SM_DONE ? 15000u : 6000u)) le_fail(c, "Controller antwortet nicht", "controller does not answer", -1);
    }
    static uint64_t looked;
    if (t - looked < 50) return;
    looked = t;
    for (int i = 0; i < nkeys; i++) if (keys[i].le) {
        int here = 0;
        for (int j = 0; j < MAXCONN; j++) if (conns[j].used && conns[j].le && le_key(conns[j].addr, les[j].atype) == &keys[i]) here = 1;
        if (!here) away = 1;
    }
    int room = 0;
    for (int i = 0; i < MAXCONN; i++) if (!conns[i].used) room = 1;
    if (scanning || le_phase) return;                            /* the menu's search */
    int want = away && room && !busy;
    if (want && le_scan == 1 && t - le_scan_t > 10000u) le_scan_set(0);      /* afresh: the radio tells of each one only once */
    le_scan_set(want);
}
