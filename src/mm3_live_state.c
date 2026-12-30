/* The shared state behind mm3_live.c. The packet is written field by field,
 * little-endian, so builds for different systems agree. */
#include <ctype.h>
#include <math.h>
#include <string.h>
#include "mm3_live_state.h"

#define MAGIC 0x324C4D4Du   /* "MML2": change the digit with the layout */

typedef struct { uint8_t *p; const uint8_t *end; int bad, reading; } Io;

static void io_bytes(Io *io, void *v, unsigned n)
{
    if (io->bad || (unsigned)(io->end - io->p) < n) {
        io->bad = 1;
        return;
    }
    if (io->reading) memcpy(v, io->p, n);
    else memcpy(io->p, v, n);
    io->p += n;
}

static void io_u32(Io *io, uint32_t *v)
{
    uint8_t b[4] = {(uint8_t)*v, (uint8_t)(*v >> 8), (uint8_t)(*v >> 16), (uint8_t)(*v >> 24)};
    io_bytes(io, b, 4);
    if (io->reading) *v = b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static void io_u64(Io *io, uint64_t *v)
{
    uint32_t lo = (uint32_t)*v, hi = (uint32_t)(*v >> 32);
    io_u32(io, &lo);
    io_u32(io, &hi);
    *v = lo | (uint64_t)hi << 32;
}

/* One layout for both directions. */
static void io_player(Io *io, LivePlayer *p)
{
    uint32_t magic = MAGIC, invites = 0, answers = 0, at;
    int i;
    io_u32(io, &magic);
    if (magic != MAGIC) io->bad = 1;
    io_u64(io, &p->xuid);
    io_bytes(io, p->name, sizeof p->name);
    io_u32(io, &p->state);
    io_bytes(io, p->playing, 8);
    io_bytes(io, p->game.id, 8);
    io_bytes(io, p->game.key, 16);
    io_bytes(io, p->game.address, 36);
    for (i = 0; i < 4; i++) io_u32(io, &p->game.slots[i]);
    io_u32(io, (uint32_t *)&p->game.mode);
    io_u32(io, (uint32_t *)&p->game.city);
    io_u32(io, (uint32_t *)&p->game.car_class);
    io_u32(io, (uint32_t *)&p->game.skill);
    for (i = 0; i < 21; i++) {
        uint32_t c = p->game.name[i];
        io_u32(io, &c);
        p->game.name[i] = (uint16_t)c;
    }
    /* Only what is in use: usually nothing, and everyone hears this once a second. */
    for (i = 0; i < LIVE_PENDING; i++) invites += p->invite[i].to != 0, answers += p->answer[i].from != 0;
    io_u32(io, &invites);
    io_u32(io, &answers);
    if (invites > LIVE_PENDING || answers > LIVE_PENDING) io->bad = 1;
    for (i = at = 0; !io->bad && at < invites; i++) {
        if (!io->reading && !p->invite[i].to) continue;
        at++;
        io_u64(io, &p->invite[i].to);
        io_bytes(io, p->invite[i].game, 8);
        io_u32(io, &p->invite[i].serial);
    }
    for (i = at = 0; !io->bad && at < answers; i++) {
        if (!io->reading && !p->answer[i].from) continue;
        at++;
        io_u64(io, &p->answer[i].from);
        io_u32(io, &p->answer[i].serial);
        io_u32(io, &p->answer[i].accepted);
    }
}

int live_same(const uint8_t *a, const uint8_t *b, unsigned n) { return !memcmp(a, b, n); }

int live_nonzero(const uint8_t *a, unsigned n)
{
    while (n--)
        if (*a++) return 1;
    return 0;
}

int live_name(char out[16], const char *typed)
{
    int n = 0;
    memset(out, 0, 16);
    for (; typed && *typed && n < 15; typed++) {
        unsigned char c = (unsigned char)*typed;
        if (c < 128 && (isalnum(c) || (c == ' ' && n && out[n - 1] != ' ')))
            out[n++] = (char)c;
    }
    if (n && out[n - 1] == ' ') out[--n] = 0;
    return n > 0;
}

uint32_t live_pack(const LivePlayer *me, uint8_t *out)
{
    LivePlayer copy = *me;
    Io io = {out, out + LIVE_PACKET_MAX, 0, 0};
    io_player(&io, &copy);
    return io.bad ? 0 : (uint32_t)(io.p - out);
}

/* Bytes from another PC: nothing in them may index or overrun anything here. */
static int live_unpack(LivePlayer *p, const uint8_t *data, uint32_t len)
{
    char name[16];
    int i;
    Io io = {(uint8_t *)(uintptr_t)data, data + len, 0, 1};
    memset(p, 0, sizeof *p);
    io_player(&io, p);
    if (io.bad || io.p != io.end || !p->xuid) return 0;
    p->name[15] = 0;
    memcpy(name, p->name, 16);
    if (!live_name(p->name, name)) memcpy(p->name, "Player", 7);
    p->game.name[20] = 0;
    p->state &= ~LIVE_FRIEND_BITS;
    for (i = 0; i < 4; i++)
        if (p->game.slots[i] > LIVE_ROOM) p->game.slots[i] = 0;   /* the game counts a host past a full private 0 as -1 free */
    /* The game list indexes tables with these: 10 modes, 2 cities, 3 levels. */
    if ((uint32_t)p->game.mode > 9 || (uint32_t)p->game.city > 1) memset(&p->game, 0, sizeof p->game);
    if ((uint32_t)p->game.skill > 2) p->game.skill = 0;
    return 1;
}

LivePlayer *live_find(LiveState *s, uint64_t xuid)
{
    for (int i = 0; xuid && i < LIVE_PLAYERS; i++)
        if (s->other[i].xuid == xuid) return &s->other[i];
    return NULL;
}

int live_receive(LiveState *s, const uint8_t *data, uint32_t len, uint32_t now)
{
    LivePlayer in, *p;
    if (!live_unpack(&in, data, len) || in.xuid == s->me.xuid) return 0;
    p = live_find(s, in.xuid);
    for (int i = 0; !p && i < LIVE_PLAYERS; i++)
        if (!s->other[i].xuid) p = &s->other[i];
    if (!p) return 0;
    in.hidden = p->xuid == in.xuid && p->hidden;
    in.seen = p->seen;
    if (memcmp(&in, p, sizeof in)) s->changes++;
    in.seen = now;
    memcpy(p, &in, sizeof in);
    if (!(in.state & LIVE_ONLINE)) {    /* signed out */
        memset(p, 0, sizeof *p);
        s->changes++;
    }
    return 1;
}

void live_expire(LiveState *s, uint32_t now)
{
    for (int i = 0; i < LIVE_PLAYERS; i++)
        if (s->other[i].xuid && now - s->other[i].seen > LIVE_EXPIRE_MS && (int32_t)(now - s->other[i].seen) > 0) {
            memset(&s->other[i], 0, sizeof s->other[i]);
            s->changes++;
        }
}

static const LiveInvite *invite_to(const LivePlayer *p, uint64_t xuid)
{
    for (int i = 0; i < LIVE_PENDING; i++)
        if (p->invite[i].to == xuid) return &p->invite[i];
    return NULL;
}

static const LiveAnswer *answer_to(const LivePlayer *p, uint64_t from, uint32_t serial)
{
    for (int i = 0; i < LIVE_PENDING; i++)
        if (p->answer[i].from == from && p->answer[i].serial == serial) return &p->answer[i];
    return NULL;
}

int live_invited(const LiveState *s, const LivePlayer *p, LiveInvite *out)
{
    const LiveInvite *v = invite_to(p, s->me.xuid);
    if (!v || answer_to(&s->me, p->xuid, v->serial)) return 0;
    if (out) *out = *v;
    return 1;
}

uint32_t live_friend(const LiveState *s, const LivePlayer *p, uint8_t game[8])
{
    uint32_t state = p->state;
    const LiveInvite *sent = invite_to(&s->me, p->xuid);
    LiveInvite got;
    memcpy(game, p->playing, 8);
    if (state & LIVE_CLOAKED) {
        state = 0;
        memset(game, 0, 8);
    }
    if (sent) {
        const LiveAnswer *a = answer_to(p, s->me.xuid, sent->serial);
        state |= LIVE_SENT_INVITE | (a ? a->accepted ? LIVE_INVITE_ACCEPTED : LIVE_INVITE_REJECTED : 0);
    }
    if (live_invited(s, p, &got)) {
        state |= LIVE_RECEIVED_INVITE;
        memcpy(game, got.game, 8);
    }
    return state;
}

void live_uninvite(LiveState *s, uint64_t to)
{
    for (int i = 0; i < LIVE_PENDING; i++)
        if (s->me.invite[i].to && (!to || s->me.invite[i].to == to)) {
            memset(&s->me.invite[i], 0, sizeof s->me.invite[i]);
            s->changes++;
        }
}

void live_invite(LiveState *s, uint64_t to, const uint8_t game[8])
{
    int at = 0;
    live_uninvite(s, to);
    for (int i = 0; i < LIVE_PENDING; i++) {        /* a free slot, or one of a player who left, or the oldest */
        if (!s->me.invite[i].to || !live_find(s, s->me.invite[i].to)) {
            at = i;
            break;
        }
        if (s->me.invite[i].serial < s->me.invite[at].serial) at = i;
    }
    s->me.invite[at].to = to;
    memcpy(s->me.invite[at].game, game, 8);
    s->me.invite[at].serial = ++s->serial;
    s->changes++;
}

int live_answer(LiveState *s, uint64_t from, int accepted)
{
    LivePlayer *p = live_find(s, from);
    LiveInvite v;
    int i, at;
    if (!p || !live_invited(s, p, &v)) return 0;
    for (i = 0; i < LIVE_PENDING; i++)
        if (s->me.answer[i].from == from) break;
    for (at = i; at == LIVE_PENDING && i > 0; i--)   /* a free slot, or one of a player who left */
        if (!live_find(s, s->me.answer[i - 1].from)) at = i - 1;
    if (at == LIVE_PENDING) at = 0;
    s->me.answer[at].from = from;
    s->me.answer[at].serial = v.serial;
    s->me.answer[at].accepted = accepted != 0;
    s->changes++;
    return 1;
}

int live_search(const LiveState *s, int mode, int city, int car_class, int skill, const LiveGame *out[LIVE_PLAYERS])
{
    int n = 0;
    for (int i = 0; i < LIVE_PLAYERS; i++) {
        const LiveGame *g = &s->other[i].game;
        if (!s->other[i].xuid || !live_nonzero(g->id, 8) || (!g->slots[0] && !g->slots[1])) continue;
        if ((mode >= 0 && g->mode != mode) || (city >= 0 && g->city != city) || (skill >= 0 && g->skill > skill))   /* skill: the most wanted */
            continue;
        if (car_class >= 0 && g->car_class != car_class) continue;   /* only games limited to it; 0xFF is any car */
        out[n++] = g;
    }
    return n;
}

int live_list(const uint8_t *row, int n, int max, int page, int *show)
{
    uint8_t keep[256] = {0};
    int i, me = -1, left = max, players = 0, seen = 0, out = 0;
    if (n > 256) n = 256;
    for (i = 0; i < n; i++) {
        if (row[i] & LIST_ME) me = i;
        if (!(row[i] & LIST_TEAM)) players++;
        else if (n > max && left > 1) { keep[i] = 1; left--; }
    }
    if (n <= max) {
        for (i = 0; i < n; i++) show[i] = i;
        return n;
    }
    if (page >= 0) {
        page %= (players + left - 1) / left;
        for (i = 0; i < n; i++)
            if (!(row[i] & LIST_TEAM) && seen++ / left == page) keep[i] = 1;
    } else {
        int each = left / 2 / (max - left > 1 ? max - left : 1), leaders = each;    /* half goes to the teams' first */
        if (me >= 0) { keep[me] = 1; left--; }
        for (i = 0; i < n && left; i++) {
            if (row[i] & LIST_TEAM) leaders = each;
            else if (!keep[i] && leaders > 0) { keep[i] = 1; leaders--; left--; }
        }
        for (i = 1; i < n && left; i++) {
            if (me - i >= 0 && !keep[me - i]) { keep[me - i] = 1; left--; }
            if (left && me + i < n && !keep[me + i]) { keep[me + i] = 1; left--; }
        }
    }
    for (i = 0; i < n; i++) if (keep[i]) show[out++] = i;
    return out;
}

uint32_t live_players_step(uint32_t now, int less)
{
    if (now < 8 || (now == 8 && less)) return 1;
    return less ? (now - 1) % 8 + 1 : 8 - now % 8;
}

void live_tags(LiveTag *tag, int n)
{
    int shown = 0;
    for (int i = 0; i < n; i++) tag[i].hide = -1;
    /* Nearest first. 140 is as far as the game itself shows a name. */
    for (int left = n; left > 0; left--) {
        LiveTag *a = NULL;
        for (int i = 0; i < n; i++)
            if (tag[i].hide < 0 && (!a || tag[i].distance < a->distance)) a = &tag[i];
        /* Letters are 10 wide, 7 in 16:9; the list ends at 185, 140 in 16:9. */
        a->hide = shown >= TAGS || a->distance > 140.0f || a->x < 0.0f || a->x > 640.0f ||
                  (a->x - 5.0f * (float)a->length < 150.0f && a->y < 300.0f);
        for (int k = 0; k < n && !a->hide; k++) {
            const LiveTag *b = &tag[k];
            a->hide = b != a && !b->hide && fabsf(a->x - b->x) < 5.0f * (float)(a->length + b->length) &&
                      fabsf(a->y - b->y) < 14.0f;
        }
        shown += !a->hide;
    }
}
