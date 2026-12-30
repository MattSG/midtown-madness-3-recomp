# Playing online

Highly experimental. The game's own **Xbox Live** and **System Link** menus work
between linked players over the internet. Up to 64 can
race together (see [Many players](#many-players)).

## Play with friends (no port forwarding)

1. **Host:** launcher > Network > **Play with friends: Host**. Send your friends the
   **Friend code** shown below it.
2. **Friends:** **Play with friends: Join** and type the code.
3. Everyone types **Your name** and picks Multiplayer > Xbox Live in the game. That
   name is already there to sign in with. The host's game must stay running.

In the Xbox Live menu:

- **Host Game** creates a race. **Quick Match** and **OptiMatch** find the races of
  the players linked by the code, not of strangers.
- **Friends** lists everyone linked by the code. From a lobby, press Y to invite.
- Downloads, Recent Players, Send Feedback and the voice settings are left out: their
  servers are gone, and there is no voice chat. What is left for a friend in the lobby
  or pause menu is the host's Kick.

System Link in the same menu works too, with the same names but
no invites. Everyone in a race
must use the same one of the two.

No accounts, addresses or router settings. The `mm3_link` program beside the game
connects the PCs directly through their routers and, where a router prevents that,
through a public relay, which adds some delay. Traffic is encrypted end to end.

- It uses [iroh](https://www.iroh.computer)'s free public servers to find the host
  and to relay. They are rate-limited and come with no uptime promise.
- Anyone with the code can join, and players' internet addresses are visible to
  each other. To get a new code, clear the box and choose Host again.

The builder does not include `mm3_link` yet. For now, [build from source](../CONTRIBUTING.md#building-from-source)
with Rust installed, and run `cargo build --release` in `link/` before building the game.
It has been tested with two copies of the game on one PC, not yet between two homes.

## Many players

The host picks the number in Host Setup > **PLAYERS**, 8 unless raised, or
later in the lobby (A on your own name). Past 8 it goes by eights, up to 64. Every car's
position reaches every player through the host's PC, so what counts is the host's upload:

| Players | Host's upload |
|---|---|
| 8 | 1 Mbit/s |
| 16 | 4 Mbit/s |
| 32 | 15 Mbit/s |
| 64 | 63 Mbit/s |

Allow a third more for the link's own overhead. Tested with 64 cars at full speed, four of
them real copies of the game on one PC and the rest stand-ins; not yet with that many people.
All six game modes ran with 62.

The player list in a race stops above the map: your own row, the first of each team and the rows
around yours. The results show everyone in turn, a new page every 4 seconds. The lobby scrolls.
With more than 8 players, only the 8 nearest cars in view have a name over them, and a name
behind a nearer one is hidden. Whoever holds the rabbit always has one.

## By address instead

This needs no outside service, but one reachable UDP port.

### One player hosts

1. **Host:** launcher > Network: turn **Network by address** and **Host online game** on and
   choose a **Room name**. Forward **Your port** (UDP 3075) on your router to this
   PC and allow the game through the firewall.
2. Give friends your public address and the room name.
3. **Everyone else:** turn **Network by address** on, enter the host's `address:3075` in
   **Join address** and the same **Room name**. No port forwarding needed.
4. In the game, everyone picks Multiplayer > Xbox Live or System Link. Any player can create
   the race; it need not be the host. The host's game must stay running.

If the host's provider shares one public address between customers (CGNAT),
forwarding cannot work: use a server, or a VPN such as Tailscale and its address.

### A server

Any Linux machine with a reachable UDP port, no game files needed:

```sh
cc -O2 -DNET_RELAY_MAIN tools/xboxrecomp/src/net/net_relay.c -o net_relay
./net_relay 3075
```

Everyone, with hosting off, enters the server's `address:3075` and a room name.
One server carries many rooms, up to 256 players.

The room name keeps groups apart. It is not a password and traffic is not
encrypted: only play with people you trust.

## Settings

`MM3_LINK=host` or `join` with `MM3_LINK_CODE`; `MM3_LIVE_NAME`; or `RECOMP_NET=nat`, `RECOMP_NET_HOST=1`, `RECOMP_NET_PEERS=address:port`,
`RECOMP_NET_ROOM`, `RECOMP_NET_PORT`. The game's log shows `[MM3_LIVE]`, `LINK:`, `RELAY:` and `NET:`
lines as players join.
