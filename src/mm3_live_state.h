/* What linked players tell each other for the Xbox Live menus (mm3_live.c):
 * who they are, the game they host, and invites. Host-only code, no guest
 * memory, so tests can run it alone. */
#ifndef MM3_LIVE_STATE_H
#define MM3_LIVE_STATE_H

#include <stdint.h>

#define LIVE_ROOM 64            /* most players in a linked game (mm3_players.c) */
#define LIVE_PLAYERS (LIVE_ROOM - 1)    /* the others */
#define LIVE_PENDING 31         /* invites, and answers, kept at once: all must fit LIVE_PACKET_MAX */
#define LIVE_EXPIRE_MS 6000
#define LIVE_PACKET_MAX 1400

/* Friend state bits, as the XDK defines them. */
#define LIVE_ONLINE          0x00000001u
#define LIVE_CLOAKED         0x00000004u
#define LIVE_SENT_INVITE     0x04000000u
#define LIVE_RECEIVED_INVITE 0x08000000u
#define LIVE_INVITE_ACCEPTED 0x10000000u
#define LIVE_INVITE_REJECTED 0x20000000u
#define LIVE_FRIEND_BITS     0xFC000000u

typedef struct {
    uint8_t id[8];              /* XNKID; all zero: no game */
    uint8_t key[16];            /* XNKEY */
    uint8_t address[36];        /* the host's XNADDR */
    uint32_t slots[4];          /* public open, private open, public filled, private filled */
    int32_t mode, city, car_class, skill;
    uint16_t name[21];
} LiveGame;

typedef struct { uint64_t to; uint8_t game[8]; uint32_t serial; } LiveInvite;
typedef struct { uint64_t from; uint32_t serial; uint32_t accepted; } LiveAnswer;

typedef struct {
    uint64_t xuid;              /* 0: empty */
    char name[16];
    uint32_t state;             /* presence bits */
    uint8_t playing[8];         /* the game they are in */
    LiveGame game;              /* the one they host */
    LiveInvite invite[LIVE_PENDING];
    LiveAnswer answer[LIVE_PENDING];
    uint32_t seen;              /* ms; receiver only */
    int hidden;                 /* removed from our friends; receiver only */
} LivePlayer;

typedef struct {
    LivePlayer me, other[LIVE_PLAYERS];
    uint32_t serial, changes;   /* changes: bumped whenever a menu would differ */
} LiveState;

int live_name(char out[16], const char *typed);              /* 0 when nothing usable was typed */
uint32_t live_pack(const LivePlayer *me, uint8_t *out);      /* bytes written, at most LIVE_PACKET_MAX */
int live_receive(LiveState *s, const uint8_t *data, uint32_t len, uint32_t now); /* 1 taken */
void live_expire(LiveState *s, uint32_t now);
int live_same(const uint8_t *a, const uint8_t *b, unsigned n);
int live_nonzero(const uint8_t *a, unsigned n);

LivePlayer *live_find(LiveState *s, uint64_t xuid);
/* This player's friend-state bits and game for one of the others. */
uint32_t live_friend(const LiveState *s, const LivePlayer *p, uint8_t game[8]);
int live_invited(const LiveState *s, const LivePlayer *p, LiveInvite *out);     /* an unanswered invite from p */
void live_invite(LiveState *s, uint64_t to, const uint8_t game[8]);
void live_uninvite(LiveState *s, uint64_t to);               /* to 0: everyone */
int live_answer(LiveState *s, uint64_t from, int accepted);
/* Joinable games matching the filters (-1: any), into out; returns the count. */
int live_search(const LiveState *s, int mode, int city, int car_class, int skill, const LiveGame *out[LIVE_PLAYERS]);

/* A list of n players too long for the screen: which rows to show, at most max,
 * in order, into show; returns how many. row: LIST_TEAM a team's own row, LIST_ME
 * this player's. page < 0 (racing): the leaders and those around this player.
 * Otherwise the page, wrapping, for a screen that shows everyone in turn. */
#define LIST_TEAM 1
#define LIST_ME   2
int live_list(const uint8_t *row, int n, int max, int page, int *show);

/* How far a press takes the number of players: by one up to 8, then by eights. */
uint32_t live_players_step(uint32_t now, int less);

/* The names over n cars, on a 640x480 screen: shows the nearest TAGS that are on it
 * and not behind a nearer one's name or the player list. */
#define TAGS 8
typedef struct { float distance, x, y; int length, hide; } LiveTag;
void live_tags(LiveTag *tag, int n);

#endif
