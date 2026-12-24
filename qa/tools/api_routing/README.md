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
`stickhub` is hard (two layers, 0.5 mm pitch, vias closer than the net class says), `cm5_minima --only ETH` has long pairs
through an ESD array over poured ground, and is larger than what zones are filled for on trial.
