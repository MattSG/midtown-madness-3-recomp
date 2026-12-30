/* What linked players tell each other for the Xbox Live menus. */
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "mm3_live_state.h"

static LiveState a, b;
static uint8_t wire[LIVE_PACKET_MAX];

static void tell(const LiveState *from, LiveState *to, uint32_t now)
{
    uint32_t n = live_pack(&from->me, wire);
    assert(n && live_receive(to, wire, n, now));
}

static LiveGame host(uint8_t id, int mode, int city, int car_class, int skill)
{
    LiveGame g = {{0}};
    g.id[1] = id;
    g.slots[0] = 7;
    g.slots[1] = 0xFFFFFFFFu;               /* what the game really sends */
    g.slots[2] = 1;
    g.mode = mode; g.city = city; g.car_class = car_class; g.skill = skill;
    g.name[0] = 'A';
    return g;
}

int main(void)
{
    char name[16];
    uint8_t game[8], id[8] = {0, 9};
    const LiveGame *found[LIVE_PLAYERS];
    uint32_t n, i;

    assert(live_name(name, "  Bob <the>  2nd!") && !strcmp(name, "Bob the 2nd"));
    assert(live_name(name, "abcdefghijklmnopqrstuvw") && strlen(name) == 15);
    assert(!live_name(name, "\xC3\xA9 !") && !live_name(name, NULL) && !name[0]);

    a.me.xuid = 1; memcpy(a.me.name, "Alice", 6); a.me.state = LIVE_ONLINE;
    b.me.xuid = 2; memcpy(b.me.name, "Bob", 4); b.me.state = LIVE_ONLINE;
    a.me.game = host(9, 3, 1, 0xFF, 1);
    memcpy(a.me.playing, id, 8);
    tell(&a, &b, 1000);
    tell(&b, &a, 1000);
    assert(!strcmp(b.other[0].name, "Alice") && b.other[0].game.name[0] == 'A' && !b.other[0].game.slots[1]);
    assert(!live_receive(&a, wire, live_pack(&a.me, wire), 1000));      /* its own echo */

    /* OptiMatch: any, each filter hit and missed; skill is the highest wanted. */
    assert(live_search(&b, -1, -1, -1, -1, found) == 1 && live_search(&b, 3, 1, -1, 1, found) == 1);
    assert(live_search(&b, 3, 1, -1, 2, found) == 1 && !live_search(&b, -1, -1, 2, -1, found) && !live_search(&b, -1, -1, -1, 0, found));
    assert(!live_search(&b, 4, -1, -1, -1, found) && !live_search(&b, -1, 0, -1, -1, found));
    a.me.game.car_class = 1;
    tell(&a, &b, 1000);
    assert(live_search(&b, -1, -1, 1, -1, found) == 1 && !live_search(&b, -1, -1, 2, -1, found));
    a.me.game.slots[0] = 0;                 /* full */
    tell(&a, &b, 1000);
    assert(!live_search(&b, -1, -1, -1, -1, found));

    /* An unchanged packet is no news; a changed one is. */
    n = b.changes;
    tell(&a, &b, 1500);
    assert(b.changes == n);

    /* Invite, decline, invite again, accept, withdraw. */
    live_invite(&a, 2, id);
    tell(&a, &b, 2000);
    assert(live_friend(&b, &b.other[0], game) & LIVE_RECEIVED_INVITE && live_same(game, id, 8));
    assert(live_answer(&b, 1, 0) && !live_answer(&b, 1, 0));
    assert(!(live_friend(&b, &b.other[0], game) & LIVE_RECEIVED_INVITE));
    tell(&b, &a, 2000);
    assert(live_friend(&a, &a.other[0], game) & LIVE_INVITE_REJECTED);
    live_invite(&a, 2, id);
    assert(!(live_friend(&a, &a.other[0], game) & LIVE_INVITE_REJECTED));
    tell(&a, &b, 2000);
    assert(live_answer(&b, 1, 1));
    tell(&b, &a, 2000);
    assert(live_friend(&a, &a.other[0], game) & LIVE_INVITE_ACCEPTED);
    live_uninvite(&a, 2);
    assert(!(live_friend(&a, &a.other[0], game) & LIVE_FRIEND_BITS));

    /* Appearing offline hides the game; an invite still arrives. */
    a.me.state |= LIVE_CLOAKED;
    tell(&a, &b, 2000);
    assert(!live_friend(&b, &b.other[0], game) && !live_nonzero(game, 8));
    a.me.state = LIVE_ONLINE;

    /* Damaged and hostile packets: every length, every single-byte change. */
    n = live_pack(&a.me, wire);
    for (i = 0; i < n; i++) assert(!live_receive(&b, wire, i, 3000));
    for (i = 0; i < n; i++) {
        LiveState t = b;
        wire[i] ^= 0xFF;
        live_receive(&t, wire, n, 3000);
        for (int p = 0; p < LIVE_PLAYERS; p++) {
            assert(!t.other[p].name[15] && !t.other[p].game.name[20]);
            assert((uint32_t)t.other[p].game.mode < 10 && (uint32_t)t.other[p].game.city < 2 &&
                   (uint32_t)t.other[p].game.skill < 3 && t.other[p].game.slots[0] <= LIVE_ROOM);
        }
        wire[i] ^= 0xFF;
    }

    /* More players than fit are left out; quiet ones go, also across the clock's wrap. */
    for (i = 10; i < 80; i++) {
        LiveState c = {{0}};
        c.me.xuid = i; c.me.state = LIVE_ONLINE;
        live_receive(&b, wire, live_pack(&c.me, wire), 0xFFFFFF00u);
    }
    assert(live_find(&b, 8 + LIVE_PLAYERS) && !live_find(&b, 9 + LIVE_PLAYERS));
    live_expire(&b, 0x100u);
    assert(live_find(&b, 8 + LIVE_PLAYERS));
    live_expire(&b, LIVE_EXPIRE_MS);
    assert(!live_find(&b, 8 + LIVE_PLAYERS));

    /* Everyone invited: the packet still fits, the oldest invites give way. */
    {
        LiveState full = {{0}}, seen = {{0}};
        full.me = a.me;
        for (i = 0; i < LIVE_PLAYERS; i++) { full.other[i].xuid = 100 + i; live_invite(&full, 100 + i, id); }
        n = live_pack(&full.me, wire);
        assert(n && n <= LIVE_PACKET_MAX && live_receive(&seen, wire, n, 1));
        for (i = 0; i < LIVE_PENDING; i++) { full.me.answer[i].from = 100 + i; }
        assert(live_pack(&full.me, wire));
        seen.me.xuid = 99 + LIVE_PLAYERS;
        assert(live_friend(&seen, &seen.other[0], game) & LIVE_RECEIVED_INVITE);
    }

    /* A long player list: leaders and neighbours in a race, every player in turn after it. */
    {
        uint8_t row[66] = {0}, met[66] = {0};
        int show[66], k, page;
        assert(live_list(row, 14, 14, -1, show) == 14 && show[13] == 13);
        for (int me = 0; me < 64; me++) {
            memset(row, 0, sizeof row);
            row[me] = LIST_ME;
            assert(live_list(row, 64, 14, -1, show) == 14 && show[0] == 0);
            for (k = 0; k < 14 && show[k] != me; k++) {}
            assert(k < 14);
            for (k = 1; k < 14; k++) assert(show[k] > show[k - 1]);
        }
        memset(row, 0, sizeof row);
        row[0] = row[33] = LIST_TEAM;
        row[5] = LIST_ME;                   /* the other team's first are there too */
        assert(live_list(row, 66, 14, -1, show) == 14);
        for (k = 0; k < 14 && show[k] != 33; k++) {}
        assert(k < 13 && show[k + 1] == 34);
        for (page = 0; page < 8; page++) {
            int count = live_list(row, 66, 10, page, show);
            assert(count == 10 && show[0] == 0);
            for (k = 0; k < count; k++) met[show[k]] = 1;
        }
        for (k = 0; k < 66; k++) assert(met[k]);
        assert(live_list(row, 66, 10, 8, show) == 10 && show[1] == 1);
    }

    {   /* The nearest name wins, a far one beside it stays, one over the player list goes. */
        LiveTag tag[] = { {40, 400, 200, 7, 0}, {10, 420, 205, 7, 0}, {50, 560, 200, 7, 0}, {5, 60, 200, 7, 0},
                          {10, 425, 230, 7, 0}, {10, 420, 205, 7, 0} };
        live_tags(tag, 6);
        assert(tag[0].hide && !tag[1].hide && !tag[2].hide && tag[3].hide && !tag[4].hide && tag[5].hide);
    }
    {   /* Only the nearest few, though there is room for all. */
        LiveTag tag[20];
        for (int i = 0; i < 20; i++) tag[i] = (LiveTag){(float)(100 - i), 400, 20.0f * (float)i, 7, 0};
        live_tags(tag, 20);
        for (int i = 0; i < 20; i++) assert(tag[i].hide == (i < 20 - TAGS));
        tag[19].x = 700;                        /* off screen: the next one gets its place */
        tag[0].distance = 141; tag[0].x = 200;
        live_tags(tag, 20);
        for (int i = 0; i < 20; i++) assert(tag[i].hide == (i < 19 - TAGS || i == 19));
    }

    {   /* 8 to 64 and back, past a number saved by an older build. */
        uint32_t n = 7;
        int presses = 0;
        for (; n < 64; presses++) n += live_players_step(n, 0);
        assert(n == 64 && presses == 8);
        for (; n > 7; presses--) n -= live_players_step(n, 1);
        assert(n == 7 && !presses);
        assert(live_players_step(10, 0) == 6 && live_players_step(10, 1) == 2);
    }

    /* Signing out is leaving. */
    tell(&a, &b, 9000);
    a.me.state = 0;
    tell(&a, &b, 9000);
    assert(!live_find(&b, 1));
    return 0;
}
