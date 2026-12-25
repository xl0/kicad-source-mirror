# Routing through the API: tools to try and to judge it

All but the two window checks work on copies in a temporary directory, with `kicad-cli api-server`, and need no display.
They want a kipy that has this tree's protocol: `PYTHONPATH=<it>`. Each file tells its call at the top.

| | |
|---|---|
| `routing.py` | The requests as Python functions, until kipy has them: ratsnest, route, pair, drag, shorten, lengths |
| `bench.py` | Strips the tracks off a routed board, routes it again, compares length, vias, DRC |
| `pairs.py` | The same for differential pairs, one by one: coupled share, skew, vias, time, DRC |
| `planes.py` | Whether routes leave the filled zones in one piece |
| `gui_check.py`, `commit_check.py` | In an open editor: undo steps, several clients and a person at once |

`pairs.py` lays each pair from pad to pad, the nearest first, without knowing the board. What to expect of the demos:
`stickhub` is hard (two layers, 0.5 mm pitch, vias closer than the net class says): 4 of 8. `cm5_minima --only ETH,USB` has long
pairs through an ESD array over poured ground: all, some seconds each, most of it for filling the zones on trial.
Not laid: the last bit in a USB-C connector whose D+ and D- pads alternate (`openair-max`, `tiny_tapeout`).

What the answer to `RouteDiffPair` says, and what to do about it:

- `RTS_OK`: compare `uncoupled` with `max_uncoupled` and `skew` with `max_skew`. The limits are only there if the board has such
  rules; the pair is laid even if it can't keep to them, and `message` says so. `uncoupled` is that of the tracks just laid,
  while the rule is for the whole nets: with several connections add them up. `skew` is of the whole nets, and only there once
  all their pads are connected.
- `RTS_NO_PATH`: `reached` is where it got stuck, `obstacles` what is near there. Move that, allow another layer, or give
  waypoints.
- `RTS_BLOCKED`: every way would cut a zone apart, or one of the nets is connected already; `message` tells which.
- `RTS_START_BLOCKED`: the pair can't leave the pads at the start at all, not even by vias of its own.
- "allow max_seconds of N or more" in `message` (or in the error): time was short, ask again with that.
- Nothing is changed unless it is `RTS_OK`.

With `ignore_zones` nothing is filled on trial (`judging_seconds` is 0). Then fill the zones after the last pair, and look for
connections that are missing.

`MatchLengths` fills once for all meanders, and once for each if that shows harm. `matched` says whether all is well; else look at
the `status` of each path.

Pairs find the most room on an empty board: with nothing else laid `stickhub` gets all 8. But a pair doesn't know what others
will need: a router that then lays the rest left 3 to 6 lines open there, and none with the pairs of the original. If lines stay
open near a pair, take it up and lay it by other waypoints or layers.
