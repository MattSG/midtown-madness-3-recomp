/* The game's own Xbox Live menus between linked players.
 *
 * MM3 links Microsoft's XOnline library, whose servers are gone. While the
 * network tunnel is on (MM3_LINK, or RECOMP_NET_HOST/RECOMP_NET_PEERS) the
 * library's entry points, all in the XONLINE section, are answered here:
 * signing in gives the name set in the launcher (MM3_LIVE_NAME), everyone on
 * the tunnel is a friend, Quick Match and OptiMatch list their games, and
 * invites travel beside the game's own frames (net_side_*). The race itself is
 * the game's normal XNet traffic. A session uses the system-link kind of key
 * XNetCreateKey makes, so XNet needs no Live security server.
 *
 * Without a tunnel the original library runs, for a real or replacement
 * service. Task handles are small tokens: the game only passes them back.
 *
 * Not carried: leaderboards, downloads, title updates, player feedback. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include "../tools/xboxrecomp/src/platform/win32_compat.h"
#endif
#include "platform/xbox_winnt.h"
#include "recomp_types.h"
#include <net/net.h>
#include "mm3_live_state.h"
#include "mm3_players.h"

#define TITLE_ID        0x4D53002Au
#define USER_SIZE       0x70u
#define FRIEND_SIZE     0x56u
#define RESULT_HEADER   0x54u
#define RESULT_SIZE     (RESULT_HEADER + 0x4Au)
#define MAX_MUTES       64

/* XOnline results the game tests for. */
#define TASK_RUNNING    0u
#define TASK_SUCCESS    0x001500F0u
#define TASK_NEWS       0x001500F1u     /* friends: a new list to fetch */
#define TASK_IDLE       0x001500F2u     /* start-up tasks: up, and may be closed; signing out waits for it */
#define LOGON_DONE      0x001510F0u
#define E_FAILED        0x80004005u

extern void sub_00170EE2(void);         /* the game's malloc: eax bytes -> eax */
extern void sub_002AF0AD(void);         /* XNetCreateKey(id, key) */
extern void sub_002AF13D(void);         /* XNetGetTitleXnAddr(address) */

enum { T_NONE, T_LOGON, T_SEARCH, T_SESSION, T_STARTUP, T_FRIENDS, T_FINISHED };
#define TASK(kind)      (0x4C560000u | (kind))

static LiveState s;
static SRWLOCK s_lock = SRWLOCK_INIT;
static HANDLE s_wake;
static volatile LONG s_signed_in;
static uint32_t s_block;                /* guest memory: users, scratch, results */
static uint32_t s_seen_changes;
static int s_finishing;                 /* the friends list was told to stop */
static LiveGame s_found[LIVE_PLAYERS];
static unsigned s_nfound;
static struct { uint64_t xuid; uint32_t flags; } s_mute[MAX_MUTES];

#define USERS           (s_block)
#define SCRATCH         (s_block + 4 * USER_SIZE)
#define RESULTS         (SCRATCH + 0x80u)
#define BLOCK_SIZE      (4 * USER_SIZE + 0x80u + LIVE_PLAYERS * (4 + RESULT_SIZE + 2))

#define ARG(i)          MEM32(g_esp + 4u + 4u * (i))
#define RET(n, value)   do { g_eax = (uint32_t)(value); g_esp += 4u + 4u * (n); return; } while (0)
/* Each hook: the original library unless players are linked. */
#define HOOK(name)      extern void name##_original(void); void name(void)
#define UNLESS_LINKED(name) if (!mm3_live_linked()) { name##_original(); return; }

int mm3_live_linked(void)
{
    static int on = -1;                 /* the launcher has run before the game starts */
    if (on < 0) {
        const char *net = getenv("RECOMP_NET"), *host = getenv("RECOMP_NET_HOST"), *peers = getenv("RECOMP_NET_PEERS");
        on = net && !strcmp(net, "nat") && ((host && *host && *host != '0') || (peers && *peers));
    }
    return on;
}

const char *mm3_live_name(void)
{
    static char name[16];
    return mm3_live_linked() && live_name(name, getenv("MM3_LIVE_NAME")) ? name : NULL;
}

static void guest_read(void *to, uint32_t va, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) ((uint8_t *)to)[i] = MEM8(va + i);
}

static void guest_write(uint32_t va, const void *from, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) MEM8(va + i) = ((const uint8_t *)from)[i];
}

static void guest_zero(uint32_t va, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) MEM8(va + i) = 0;
}

static uint64_t guest_xuid(uint32_t va) { return MEM32(va) | (uint64_t)MEM32(va + 4) << 32; }

static void task(uint32_t where, uint32_t kind)
{
    if (where) MEM32(where) = TASK(kind);
}

/* ---- telling the others ------------------------------------------------ */

static void received(const uint8_t *data, uint32_t len)
{
    AcquireSRWLockExclusive(&s_lock);
    live_receive(&s, data, len, GetTickCount());
    ReleaseSRWLockExclusive(&s_lock);
}

/* Once a second and at each change. Unreliable, so it always says everything. */
static DWORD WINAPI teller(LPVOID unused)
{
    uint8_t out[LIVE_PACKET_MAX];
    int was_in = 0;
    (void)unused;
    for (;;) {
        LivePlayer me;
        int in;
        WaitForSingleObject(s_wake, 1000);
        AcquireSRWLockExclusive(&s_lock);
        live_expire(&s, GetTickCount());
        me = s.me;
        ReleaseSRWLockExclusive(&s_lock);
        in = s_signed_in != 0;
        if (!in) me.state = 0;          /* signed out: said once, then silence */
        if (in || was_in)
            net_side_send(out, live_pack(&me, out));
        was_in = in;
    }
    return 0;
}

static void changed(void) { SetEvent(s_wake); }

static int start(void)
{
    uint32_t saved_ecx = g_ecx, saved_edx = g_edx;
    if (s_block) return 1;
    g_eax = BLOCK_SIZE;
    PUSH32(g_esp, 0);
    sub_00170EE2();
    s_block = g_eax;
    g_ecx = saved_ecx;
    g_edx = saved_edx;
    if (!s_block) return 0;
    guest_zero(s_block, BLOCK_SIZE);
    if (!live_name(s.me.name, getenv("MM3_LIVE_NAME"))) memcpy(s.me.name, "Player", 7);
    /* A new identity each run is enough: friends are whoever is linked now. */
    LARGE_INTEGER ticks;
    QueryPerformanceCounter(&ticks);
    uint64_t x = (uint64_t)ticks.QuadPart ^ (uint64_t)time(NULL) << 32 ^ (uint64_t)GetCurrentProcessId() << 20;
    x = (x ^ x >> 30) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ x >> 27) * 0x94D049BB133111EBull;
    s.me.xuid = 0x0009000000000000ull | ((x ^ x >> 31) & 0xFFFFFFFFFFFFull) | 1u;
    s.me.state = LIVE_ONLINE;
    s_wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    net_side_listen(received);
    HANDLE thread = CreateThread(NULL, 0, teller, NULL, 0, NULL);
    if (thread) CloseHandle(thread);
    fprintf(stderr, "[MM3_LIVE] Xbox Live menus between linked players, as \"%s\"\n", s.me.name);
    fflush(stderr);
    return 1;
}

/* ---- start-up, sign-in ------------------------------------------------- */

HOOK(sub_002967CF)                      /* XOnlineStartup(params) */
{
    UNLESS_LINKED(sub_002967CF)
    RET(1, start() ? 0 : E_FAILED);
}

HOOK(sub_002968BA)                      /* XOnlineCleanup() */
{
    UNLESS_LINKED(sub_002968BA)
    InterlockedExchange(&s_signed_in, 0);
    if (s_wake) changed();
    RET(0, 0);
}

static void write_user(uint32_t va)
{
    guest_zero(va, USER_SIZE);
    MEM32(va) = (uint32_t)s.me.xuid;
    MEM32(va + 4) = (uint32_t)(s.me.xuid >> 32);
    guest_write(va + 0xC, s.me.name, 16);
}

HOOK(sub_00296236)                      /* XOnlineGetUsers(users, count): the accounts on this console */
{
    UNLESS_LINKED(sub_00296236)
    if (!start()) RET(2, E_FAILED);
    write_user(ARG(0));
    MEM32(ARG(1)) = 1;
    RET(2, 0);
}

HOOK(sub_00296241)                      /* XOnlineLogon(users, services, count, event, task) */
{
    UNLESS_LINKED(sub_00296241)
    if (!start()) RET(5, E_FAILED);
    guest_zero(USERS, 4 * USER_SIZE);
    write_user(USERS);
    task(ARG(4), T_LOGON);
    AcquireSRWLockExclusive(&s_lock);
    s.me.state = LIVE_ONLINE;
    ReleaseSRWLockExclusive(&s_lock);
    InterlockedExchange(&s_signed_in, 1);
    changed();
    RET(5, 0);
}

HOOK(sub_00296250) { UNLESS_LINKED(sub_00296250) RET(1, LOGON_DONE); }  /* XOnlineLogonTaskGetResults(task) */
HOOK(sub_0029625B) { UNLESS_LINKED(sub_0029625B) RET(0, USERS); }       /* XOnlineGetLogonUsers() */
HOOK(sub_00296266) { UNLESS_LINKED(sub_00296266) RET(2, 0); }           /* XOnlineGetServiceInfo(service, info) */
HOOK(sub_0029627C) { UNLESS_LINKED(sub_0029627C) RET(1, E_FAILED); }    /* XOnlineTitleUpdate(context) */

/* ---- tasks ------------------------------------------------------------- */

HOOK(sub_00296220)                      /* XOnlineTaskContinue(task) */
{
    uint32_t result = E_FAILED;
    UNLESS_LINKED(sub_00296220)
    switch (ARG(0) ^ TASK(0)) {
    case T_LOGON:        result = LOGON_DONE; break;
    case T_STARTUP:      result = TASK_IDLE; break;
    case T_SEARCH:
    case T_SESSION:
    case T_FINISHED:     result = TASK_SUCCESS; break;
    case T_FRIENDS:
        AcquireSRWLockShared(&s_lock);
        result = s_finishing ? TASK_SUCCESS : s.changes != s_seen_changes ? TASK_NEWS : TASK_RUNNING;
        ReleaseSRWLockShared(&s_lock);
        break;
    }
    RET(1, result);
}

HOOK(sub_0029622B)                      /* XOnlineTaskClose(task) */
{
    UNLESS_LINKED(sub_0029622B)
    if (ARG(0) == TASK(T_LOGON)) {
        InterlockedExchange(&s_signed_in, 0);
        AcquireSRWLockExclusive(&s_lock);
        memset(&s.me.game, 0, sizeof s.me.game);
        memset(s.me.playing, 0, 8);
        live_uninvite(&s, 0);
        ReleaseSRWLockExclusive(&s_lock);
        changed();
    }
    RET(1, 0);
}

/* ---- hosting ----------------------------------------------------------- */

/* pAttributes: {id | type, changed, value or pointer, high dword or length}. */
static void read_game(uint32_t slots, uint32_t count, uint32_t attributes)
{
    LiveGame g = s.me.game;
    g.slots[2] = MEM32(slots);          /* public taken, public free, private taken, private free */
    g.slots[0] = MEM32(slots + 4);
    g.slots[3] = MEM32(slots + 8);
    g.slots[1] = MEM32(slots + 12);
    for (uint32_t i = 0; i < count && i < 16; i++) {
        uint32_t a = attributes + i * 16u, value = MEM32(a + 8);
        switch (MEM32(a)) {
        case 1: g.mode = (int32_t)value; break;
        case 2: g.city = (int32_t)value; break;
        case 5: g.car_class = (int32_t)value; break;
        case 6: g.skill = (int32_t)value; break;
        case 0x00100003u: {
            int n = 0;
            for (; value && n < 20 && MEM16(value + 2u * n); n++) g.name[n] = MEM16(value + 2u * n);
            for (; n < 21; n++) g.name[n] = 0;
        }
        }
    }
    AcquireSRWLockExclusive(&s_lock);
    s.me.game = g;
    ReleaseSRWLockExclusive(&s_lock);
    changed();
}

HOOK(sub_00296287)                      /* XOnlineMatchSessionCreate(4 slot counts, n, attributes, event, task) */
{
    UNLESS_LINKED(sub_00296287)
    if (!start()) RET(8, E_FAILED);
    uint32_t slots = g_esp + 4u, count = ARG(4), attributes = ARG(5), where = ARG(7), address = 0;
    PUSH32(g_esp, SCRATCH + 8);
    PUSH32(g_esp, SCRATCH);
    PUSH32(g_esp, 0);
    sub_002AF0AD();
    if (!g_eax) {
        PUSH32(g_esp, SCRATCH + 24);
        PUSH32(g_esp, 0);
        sub_002AF13D();
        address = g_eax;                /* 0: the adapter has no address yet */
    }
    if (!address) RET(8, E_FAILED);
    AcquireSRWLockExclusive(&s_lock);
    guest_read(s.me.game.id, SCRATCH, 8);
    guest_read(s.me.game.key, SCRATCH + 8, 16);
    guest_read(s.me.game.address, SCRATCH + 24, 36);
    ReleaseSRWLockExclusive(&s_lock);
    read_game(slots, count, attributes);
    fprintf(stderr, "[MM3_LIVE] hosting: mode %d, city %d, %u free\n", s.me.game.mode, s.me.game.city,
            s.me.game.slots[0] + s.me.game.slots[1]);
    fflush(stderr);
    task(where, T_SESSION);
    RET(8, 0);
}

HOOK(sub_00296296)                      /* XOnlineMatchSessionUpdate(id, 4 slot counts, n, attributes, event, task) */
{
    UNLESS_LINKED(sub_00296296)
    read_game(g_esp + 12u, ARG(6), ARG(7));
    if (getenv("MM3_LIVE_TRACE"))
        fprintf(stderr, "[MM3_LIVE] game: type %d city %d class %d skill %d, slots %u %u %u %u\n", s.me.game.mode,
                s.me.game.city, s.me.game.car_class, s.me.game.skill, s.me.game.slots[0], s.me.game.slots[1],
                s.me.game.slots[2], s.me.game.slots[3]);
    task(ARG(9), T_SESSION);
    RET(10, 0);
}

HOOK(sub_002962C6)                      /* XOnlineMatchSessionGetInfo(task, id, key) */
{
    UNLESS_LINKED(sub_002962C6)
    guest_write(ARG(1), s.me.game.id, 8);
    guest_write(ARG(2), s.me.game.key, 16);
    RET(3, 0);
}

HOOK(sub_002962D1)                      /* XOnlineMatchSessionDelete(id, event, task) */
{
    UNLESS_LINKED(sub_002962D1)
    AcquireSRWLockExclusive(&s_lock);
    memset(&s.me.game, 0, sizeof s.me.game);
    ReleaseSRWLockExclusive(&s_lock);
    changed();
    task(ARG(3), T_FINISHED);
    RET(4, 0);
}

/* ---- finding ----------------------------------------------------------- */

HOOK(sub_002962EF)                      /* XOnlineMatchSessionFindFromID(id, event, task) */
{
    uint8_t id[8];
    UNLESS_LINKED(sub_002962EF)
    guest_read(id, g_esp + 4u, 8);
    s_nfound = 0;
    AcquireSRWLockShared(&s_lock);
    for (int i = 0; i < LIVE_PLAYERS && !s_nfound; i++)
        if (s.other[i].xuid && live_nonzero(id, 8) && live_same(s.other[i].game.id, id, 8))
            s_found[s_nfound++] = s.other[i].game;
    ReleaseSRWLockShared(&s_lock);
    task(ARG(3), T_SEARCH);
    RET(4, 0);
}

HOOK(sub_0029630D)                      /* XOnlineMatchSearch(procedure, max, n, attributes, size, event, task) */
{
    int32_t want[4] = {-1, -1, -1, -1}; /* game type, city, car class, skill: as sub_002297F8 passes them */
    const LiveGame *found[LIVE_PLAYERS];
    UNLESS_LINKED(sub_0029630D)
    for (uint32_t i = 0; i < 4 && i < ARG(2); i++)
        if (MEM32(ARG(3) + i * 16u) == 0) want[i] = (int32_t)MEM32(ARG(3) + i * 16u + 8u);
    AcquireSRWLockShared(&s_lock);
    s_nfound = (unsigned)live_search(&s, want[0], want[1], want[2], want[3], found);
    if (s_nfound > ARG(1)) s_nfound = ARG(1);
    for (unsigned i = 0; i < s_nfound; i++) s_found[i] = *found[i];
    ReleaseSRWLockShared(&s_lock);
    fprintf(stderr, "[MM3_LIVE] search type %d city %d class %d skill %d: %u found\n",
            want[0], want[1], want[2], want[3], s_nfound);
    fflush(stderr);
    task(ARG(6), T_SEARCH);
    RET(7, 0);
}

HOOK(sub_0029631C)                      /* XOnlineMatchSearchGetResults(task, results, count) */
{
    UNLESS_LINKED(sub_0029631C)
    for (unsigned i = 0; i < s_nfound; i++) {
        uint32_t r = RESULTS + LIVE_PLAYERS * 4u + i * (RESULT_SIZE + 2u);
        const LiveGame *g = &s_found[i];
        MEM32(RESULTS + i * 4u) = r;
        guest_zero(r, RESULT_SIZE);
        MEM32(r) = RESULT_SIZE;
        guest_write(r + 0x04, g->id, 8);
        guest_write(r + 0x0C, g->address, 36);
        guest_write(r + 0x30, g->key, 16);
        for (int k = 0; k < 4; k++) MEM32(r + 0x40u + 4u * k) = g->slots[k];
        MEM32(r + 0x50) = 5;
        /* The attributes as MatchSearchParse hands them over: 8, 8, name, 8, 8. */
        MEM32(r + RESULT_HEADER) = (uint32_t)g->mode;
        MEM32(r + RESULT_HEADER + 0x08) = (uint32_t)g->city;
        guest_write(r + RESULT_HEADER + 0x10, g->name, sizeof g->name);
        MEM32(r + RESULT_HEADER + 0x3A) = (uint32_t)g->car_class;
        MEM32(r + RESULT_HEADER + 0x42) = (uint32_t)g->skill;
    }
    MEM32(ARG(1)) = RESULTS;
    MEM32(ARG(2)) = s_nfound;
    RET(3, 0);
}

HOOK(sub_00296327)                      /* XOnlineMatchSearchParse(result, n, spec, session) */
{
    uint8_t attributes[0x4A];
    UNLESS_LINKED(sub_00296327)
    guest_read(attributes, ARG(0) + RESULT_HEADER, sizeof attributes);
    guest_write(ARG(3), attributes, sizeof attributes);
    RET(4, 0);
}

HOOK(sub_00296332) { UNLESS_LINKED(sub_00296332) RET(3, ARG(0) * RESULT_SIZE); }   /* XOnlineMatchSearchResultsLen */

/* ---- presence, friends, invites ---------------------------------------- */

HOOK(sub_0029633D) { UNLESS_LINKED(sub_0029633D) RET(1, ARG(0) == TITLE_ID); }     /* XOnlineTitleIdIsSameTitle(id) */

HOOK(sub_00296348)                      /* XOnlineNotificationSetState(user, flags, id, size, data) */
{
    uint32_t flags = ARG(1);
    uint8_t game[8];
    UNLESS_LINKED(sub_00296348)
    guest_read(game, g_esp + 12u, 8);
    if (!(flags & LIVE_ONLINE)) flags |= LIVE_ONLINE | LIVE_CLOAKED;    /* "appear offline" */
    AcquireSRWLockExclusive(&s_lock);
    s.me.state = flags & ~LIVE_FRIEND_BITS;
    if (!live_same(s.me.playing, game, 8)) live_uninvite(&s, 0);        /* those were to the last game */
    memcpy(s.me.playing, game, 8);
    ReleaseSRWLockExclusive(&s_lock);
    changed();
    RET(6, 0);
}

HOOK(sub_0029636C)                      /* XOnlineGetNotification(user, type): 1 is a game invite */
{
    int pending = 0;
    UNLESS_LINKED(sub_0029636C)
    if (ARG(1) == 1) {
        AcquireSRWLockShared(&s_lock);
        for (int i = 0; i < LIVE_PLAYERS; i++)
            pending |= s.other[i].xuid && !s.other[i].hidden && live_invited(&s, &s.other[i], NULL);
        ReleaseSRWLockShared(&s_lock);
    }
    RET(2, pending);
}

HOOK(sub_00296377) { UNLESS_LINKED(sub_00296377) task(ARG(1), T_STARTUP); RET(2, 0); }  /* XOnlineFriendsStartup */

HOOK(sub_00296382)                      /* XOnlineFriendsEnumerate(user, event, task) */
{
    UNLESS_LINKED(sub_00296382)
    s_seen_changes = s.changes - 1;     /* the first look is always news */
    task(ARG(2), T_FRIENDS);
    s_finishing = 0;
    RET(3, 0);
}

/* XOnlineFriendsEnumerateFinish(task): the enumeration reports success next. */
HOOK(sub_0029638D) { UNLESS_LINKED(sub_0029638D) s_finishing = 1; RET(1, 0); }

HOOK(sub_00296398)                      /* XOnlineFriendsGetLatest(user, max, friends) -> count */
{
    uint32_t n = 0, max = ARG(1), va = ARG(2);
    UNLESS_LINKED(sub_00296398)
    AcquireSRWLockShared(&s_lock);
    s_seen_changes = s.changes;
    for (int i = 0; i < LIVE_PLAYERS && n < max; i++) {
        const LivePlayer *p = &s.other[i];
        uint8_t game[8];
        uint32_t state;
        if (!p->xuid || p->hidden) continue;
        state = live_friend(&s, p, game);
        guest_zero(va, FRIEND_SIZE);
        MEM32(va) = (uint32_t)p->xuid;
        MEM32(va + 4) = (uint32_t)(p->xuid >> 32);
        guest_write(va + 0x0C, p->name, 16);
        MEM32(va + 0x1C) = state;
        guest_write(va + 0x28, game, 8);
        MEM32(va + 0x30) = state ? TITLE_ID : 0;
        va += FRIEND_SIZE;
        n++;
    }
    ReleaseSRWLockShared(&s_lock);
    RET(3, n);
}

HOOK(sub_002963A3)                      /* XOnlineFriendsGetTitleName(id, language, max, name) */
{
    static const char name[] = "Midtown Madness 3";
    UNLESS_LINKED(sub_002963A3)
    for (uint32_t i = 0; i < sizeof name && i < ARG(2); i++)
        MEM16(ARG(3) + 2u * i) = ARG(0) == TITLE_ID ? name[i] : 0;
    RET(4, 0);
}

HOOK(sub_002963AE)                      /* XOnlineFriendsRemove(user, friend): until either player restarts */
{
    LivePlayer *p;
    UNLESS_LINKED(sub_002963AE)
    AcquireSRWLockExclusive(&s_lock);
    if ((p = live_find(&s, guest_xuid(ARG(1)))) != NULL) {
        p->hidden = 1;
        s.changes++;
    }
    ReleaseSRWLockExclusive(&s_lock);
    RET(2, 0);
}

HOOK(sub_002963B9)                      /* XOnlineFriendsRequest(user, xuid): brings back a removed friend */
{
    LivePlayer *p;
    UNLESS_LINKED(sub_002963B9)
    AcquireSRWLockExclusive(&s_lock);
    if ((p = live_find(&s, guest_xuid(g_esp + 8u))) != NULL && p->hidden) {
        p->hidden = 0;
        s.changes++;
    }
    ReleaseSRWLockExclusive(&s_lock);
    RET(4, 0);
}

HOOK(sub_0029641D) { UNLESS_LINKED(sub_0029641D) RET(3, 0); }   /* XOnlineFriendsAnswerRequest: there are none */

HOOK(sub_002963DB)                      /* XOnlineFriendsGameInvite(user, id, n, friends) */
{
    uint8_t game[8];
    UNLESS_LINKED(sub_002963DB)
    guest_read(game, g_esp + 8u, 8);
    AcquireSRWLockExclusive(&s_lock);
    for (uint32_t i = 0; i < ARG(3) && i < 100; i++)
        if (live_find(&s, guest_xuid(ARG(4) + i * FRIEND_SIZE)))
            live_invite(&s, guest_xuid(ARG(4) + i * FRIEND_SIZE), game);
    ReleaseSRWLockExclusive(&s_lock);
    changed();
    RET(5, 0);
}

HOOK(sub_002963FC)                      /* XOnlineFriendsRevokeGameInvite(user, id, n, friends): n 0, everyone */
{
    UNLESS_LINKED(sub_002963FC)
    AcquireSRWLockExclusive(&s_lock);
    if (!ARG(3)) live_uninvite(&s, 0);
    for (uint32_t i = 0; i < ARG(3) && i < 100; i++)
        if (guest_xuid(ARG(4) + i * FRIEND_SIZE)) live_uninvite(&s, guest_xuid(ARG(4) + i * FRIEND_SIZE));
    ReleaseSRWLockExclusive(&s_lock);
    changed();
    RET(5, 0);
}

HOOK(sub_00296428)                      /* XOnlineFriendsAnswerGameInvite(user, friend, answer): 1 accepts */
{
    UNLESS_LINKED(sub_00296428)
    AcquireSRWLockExclusive(&s_lock);
    live_answer(&s, guest_xuid(ARG(1)), ARG(2) == 1);
    ReleaseSRWLockExclusive(&s_lock);
    changed();
    RET(3, 0);
}

/* XOnlineFriendsGetAcceptedGameInvite: one accepted in another title. Never. */
HOOK(sub_00296433) { UNLESS_LINKED(sub_00296433) RET(1, 1); }

/* ---- muting ------------------------------------------------------------ */

HOOK(sub_0029644D) { UNLESS_LINKED(sub_0029644D) task(ARG(1), T_STARTUP); RET(2, 0); }  /* XOnlineMutelistStartup */

HOOK(sub_0029643E)                      /* XOnlineMutelistGet(user, max, event, task, list, count) */
{
    uint32_t n = 0, va = ARG(4);
    UNLESS_LINKED(sub_0029643E)
    for (int i = 0; i < MAX_MUTES && n < ARG(1); i++)
        if (s_mute[i].xuid) {
            guest_zero(va + n * 16u, 16);
            MEM32(va + n * 16u) = (uint32_t)s_mute[i].xuid;
            MEM32(va + n * 16u + 4) = (uint32_t)(s_mute[i].xuid >> 32);
            MEM32(va + n * 16u + 8) = s_mute[i].flags;
            n++;
        }
    MEM32(ARG(5)) = n;
    task(ARG(3), T_FINISHED);
    RET(6, 0);
}

static void mute(uint64_t xuid, uint32_t flags, int on)
{
    int free_slot = -1;
    for (int i = 0; i < MAX_MUTES; i++) {
        if (s_mute[i].xuid == xuid) s_mute[i].xuid = 0;
        if (!s_mute[i].xuid && free_slot < 0) free_slot = i;
    }
    if (on && xuid && free_slot >= 0) {
        s_mute[free_slot].xuid = xuid;
        s_mute[free_slot].flags = flags;
    }
}

HOOK(sub_00296458) { UNLESS_LINKED(sub_00296458) mute(guest_xuid(g_esp + 8u), ARG(3), 1); RET(4, 0); }  /* MutelistAdd */
HOOK(sub_0029647A) { UNLESS_LINKED(sub_0029647A) mute(guest_xuid(g_esp + 8u), 0, 0); RET(4, 0); }       /* MutelistRemove */

HOOK(sub_0029649C)                      /* XOnlineFeedbackSend(user, xuid, type, data, event, task): nobody to send it to */
{
    UNLESS_LINKED(sub_0029649C)
    task(ARG(7), T_FINISHED);
    RET(8, 0);
}

/* ---- menu actions that leave the game ---------------------------------- */

/* No Xbox Live accounts are made here, so the sign-in screen does not offer it:
 * Y and its "New Account" help show while the menu's varLoginState (+40) is 1,
 * so it is not told. The texts lose that part in mm3_custom_car_names.c. */
HOOK(sub_0010E52D)
{
    uint32_t screen = g_ecx, state = MEM32(screen + 0x40);
    MEM32(screen + 0x40) = 0;
    sub_0010E52D_original();
    MEM32(screen + 0x40) = state;
}
HOOK(sub_00182CCB) { RET(2, 0); }       /* A, with no account: the dashboard, to make one */

/* "Downloads" restarts into Microsoft's downloader, which has nothing to reach. */
HOOK(sub_00229D00) { UNLESS_LINKED(sub_00229D00) RET(0, 0); }
