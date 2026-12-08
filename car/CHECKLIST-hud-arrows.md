# Car visit: CarPlay navigation arrows on the HUD over the cable

What changed (2026-12-02, host tests only, never on a car):
- `cp_iap2dev.c`: when the head unit's side asks for route guidance (StartRouteGuidanceUpdates 5200, sent by nbt-aa's
  HUD proxy `nbt-cpadapter`: "RGD start submitted"), the iPhone's RouteGuidanceUpdate 5201, manoeuvres 5202 and lane
  guidance 5204 go to it, with the display id it asked for, only the ones mm-ipod's identification takes, and only if
  the display on its side declares limits at least as large as ours (names 64, 6 manoeuvres, lanes 64/6). The route
  the iPhone sent before that (usually all of it: iOS sends each manoeuvre once) is kept and replayed; the proxy asks
  again every 30 s and each ask replays it (watch for a HUD flicker at that rhythm). 5200 itself is not passed to the
  iPhone: the bridge subscribes for its own display at the start, as before.
- Messages to mm-ipod now respect its window of outstanding packets (10 on the car, from its SYN).
- `cp_iap2.c`: with `--iap2-factory` the identification offers lane guidance (5204, display limits 7 and 8, as upstream
  `cc672a5`). If the iPhone rejects it, the identification without lanes is sent once more
  ("iap2: identifying again without lane guidance") instead of ending the session.

Added 2026-12-08 (host tests only, never on a car):
- Our display now keeps 6 manoeuvres and 6 lane pictures (was 8 and 8). The mm-ipod hooks with readable source
  (st1ng's, ftojke's) declare 6 and 6, and with 8 here nothing would have been passed to such a hook. What the car's
  hook declares is still unknown: section 2b's line shows it.
- USB, from upstream: transfers go to io-usb without a time limit and running ones are ended before the disconnect
  (`fef734a`: io-usb crashed on a freed transfer's timer and restarted the head unit, on the old NBT); timed waits on
  the monotonic clock (`ed604c2`), also our 1 s wait for mm-ipod's acknowledgements; one lock for the transfer
  hand-over and the close.

Bridge to install: `nbt-carplay-evo/out/nbt_carplay.stripped` built from the change, SHA-256 `242b4b31…` (linked
against the same Mbed TLS as the car's build). The 2026-12-02 build `5d5c1029…` never went to the car. The car runs `32ec4c09…` (commit `acdddb4`, same Mbed TLS): keep it
for the rollback.

## 0. Preparation
- iPhone: Wi-Fi off, iDrive → Mobile devices → iPhone mode "Apple CarPlay".
- A navigation app ready; in 2b its route is started **before** the cable goes in (tests the replay). Apple Maps first,
  then Google Maps or Waze. (Some apps send no route guidance over iAP2 at all.)
- `./car-chip-test.sh auto-check` (read): `nbt_carplay: DIFFERENT from here` is expected; `conn_patch`, `cpd.sh` and the
  adapter `same as here`. Anything else: stop.

## 1. Install (flash, "yes")
1. `./car-chip-test.sh auto-off` (stops the service; the running binary must not be overwritten).
2. `./car-chip-test.sh auto-install` → "installed". Then `auto-check`: `nbt_carplay: same as here`.

## 2. Manual runs (RAM log)
**2a, no route first.** No navigation running. `./car-chip-test.sh auto-try`, plug in the cable. Expect what worked
before: CarPlay, sound, the track on the HUD, the wheel keys; and no `iap2: identifying again without lane guidance`
(the iPhone accepted the identification with lanes). `iap2dev: mm-ipod's SYN: … 10 packets outstanding`. Pull the cable.

**2b, with a route.** Start a route, run `auto-try` again, plug in the cable. In the summary and `auto-try.txt`:
- `iap2dev: mm-ipod's side has a route guidance display: id …, limits (2..8): …` — **write these numbers down**: if
  any of 2..6 is below 64/64/64/64/6 (or 7, 8 below 64/6 for lanes), nothing is passed on (`… takes less than ours`)
  and our limits must be lowered to match before the next try;
- `iap2dev: mm-ipod's side wants route guidance for display … (parameters …)`;
- `iap2dev: the iPhone's route replayed to mm-ipod (N manoeuvres, M messages)` with N > 0;
- at the end `iap2dev: off (…, K of them route guidance)` with K > 0;
- `nbt-aa:` lines: "RGD start submitted", ideally fewer "resubmitted" than before; **no** "RX lost sync".
By eye: the arrow and the distance on the HUD; the next turn after one is passed; lanes if the app sends them.
**Regression check after a few minutes of guidance:** next track on the wheel still changes the title on the HUD and in
the cluster. If it stopped, the route messages reached the stock mm-ipod instead of the proxy (it is said to stop
reading after about 20 unknown messages): pull the cable and roll back.

Bad signs (note them, then decide): `iap2: identifying again without lane guidance` (the iPhone refused lanes: arrows may
still work); `route guidance 52xx not passed on: …` (the reason is in the line); a blank HUD with K > 0 (the proxy got the
messages but drew nothing: `nbt-aa-pull` for `/dev/shmem/nbt-cpadapter.status`, and read
`/dev/shmem/nbt-hud-guide.log` over the same SSH); CarPlay dropping, the HMI stalling.

## 3. Re-plug and wireless
1. Pull the cable and plug it back within 3 s, twice: CarPlay and the arrows come back. (On other Harman units a
   route guidance hook once held the iAP2 driver after fast re-plugs until a restart.)
2. Start a new route while connected: the arrows follow it.
3. Wi-Fi on, no cable: wireless CarPlay with its HUD arrows as before.
4. USB change: after each pull the head unit stays up (ping and SSH answer; no new `/var/dump/io-usb.core`). In the log
   a `usb: N transfer(s) did not end before the disconnect` line is worth noting, not a stop. If CarPlay over the cable
   now starts slower, stalls or drops (reads now wait across calls), note when and roll back.

## 4. Autostart (flash, "yes")
`./car-chip-test.sh auto-on`, reboot the head unit, `auto-check`; then without the laptop: cable + route → arrows.

## Rollback
Put the previous bridge (`32ec4c09…`, rebuild commit `acdddb4` with the same Mbed TLS) at
`nbt-carplay-evo/out/nbt_carplay.stripped`, then `auto-off`, `auto-install`, `auto-on`.
