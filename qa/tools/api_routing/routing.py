"""The router through the API: what kipy's Board should offer as methods, here as functions on it."""
from kipy.board_types import unwrap
from kipy.geometry import Vector2
from kipy.proto.board import board_routing_pb2 as pb
from kipy.proto.board.board_types_pb2 import BoardLayer
from kipy.proto.common.types.base_types_pb2 import KIID

SHOVE, WALK_AROUND, HIGHLIGHT_COLLISIONS = pb.RM_SHOVE, pb.RM_WALK_AROUND, pb.RM_HIGHLIGHT_COLLISIONS
F, B = BoardLayer.BL_F_Cu, BoardLayer.BL_B_Cu


def get_ratsnest(board, nets=()):
    """The missing connections, shortest first: [pb.RatsnestEdge]. nets: names; all if none given."""
    command = pb.GetRatsnest(board=board.document)
    for net in nets:
        command.nets.add(name=net)
    return list(board.client.send(command, pb.RatsnestResponse).edges)


def _end(target, out):
    """target: an item, its id, a Vector2, or (item or id, Vector2)"""
    item, position = target if isinstance(target, tuple) else (None, target) if isinstance(target, Vector2) else (target, None)
    if item is not None:
        out.item.CopyFrom(item if isinstance(item, KIID) else item.id)
    if position is not None:
        out.position.CopyFrom(position.proto)


def route(board, start, end=None, *, net=None, start_layer=None, layers=(), width=None, via=None, mode=SHOVE,
          waypoints=(), vias=True, rip_up=False, max_seconds=None):
    """Lay one connection; pb.RouteConnectionResponse says how it went, its `status` is RTS_OK if it is there.

    start, end: see _end; without an end, to whatever is left of the net. Sizes in nm, via is (diameter, drill).
    waypoints: Vector2, or (Vector2, layer to change to there).
    rip_up: connections of others may be taken up and laid elsewhere if there is no room; those are in ripped_up.
    max_seconds: then it is given up, after 5 by default; what judging the zones took is in judging_seconds."""
    command = pb.RouteConnection(mode=mode, no_vias=not vias, rip_up=rip_up, layers=layers, start_layer=start_layer or 0)
    command.header.document.CopyFrom(board.document)
    _end(start, command.start)
    if end is not None:
        _end(end, command.end)
    if net:
        command.net.name = net
    if max_seconds:
        command.max_seconds = max_seconds
    if width:
        command.track_width.value_nm = width
    if via:
        command.via_diameter.value_nm, command.via_drill.value_nm = via
    for point in waypoints:
        position, layer = point if isinstance(point, tuple) else (point, 0)
        command.waypoints.add(position=position.proto, layer=layer)
    return board.client.send(command, pb.RouteConnectionResponse)


def route_pair(board, start, end, *, net=None, layers=(), waypoints=(), vias=True, max_seconds=None, ignore_zones=False):
    """Lay a differential pair; pb.RouteDiffPairResponse says how it went, with lengths, skew and what is not coupled.

    start, end: an item or its id (a pad, via or loose track of either net), a tuple of two, one of each net, or a Vector2,
    where it goes on from the loose ends there or ends in the open. waypoints: as with route().
    ignore_zones: don't fill the zones on trial; the caller fills and checks them at the end."""
    command = pb.RouteDiffPair(no_vias=not vias, layers=layers, ignore_zones=ignore_zones)
    command.header.document.CopyFrom(board.document)
    for target, out in ((start, command.start), (end, command.end)):
        if isinstance(target, Vector2):
            out.position.CopyFrom(target.proto)
            continue
        for item, field in zip(target if isinstance(target, tuple) else (target,), (out.item, out.partner)):
            field.CopyFrom(item if isinstance(item, KIID) else item.id)
    if net:
        command.net.name = net
    if max_seconds:
        command.max_seconds = max_seconds
    for point in waypoints:
        position, layer = point if isinstance(point, tuple) else (point, 0)
        command.waypoints.add(position=position.proto, layer=layer)
    return board.client.send(command, pb.RouteDiffPairResponse)


def drag(board, items, offset, mode=SHOVE, max_seconds=None):
    """Move footprints, tracks and vias by a Vector2, their tracks following: pb.DragItemsResponse"""
    command = pb.DragItems(offset=offset.proto, mode=mode)
    if max_seconds:
        command.max_seconds = max_seconds
    command.header.document.CopyFrom(board.document)
    for item in items:
        command.items.append(item if isinstance(item, KIID) else item.id)
    return board.client.send(command, pb.DragItemsResponse)


def shorten(board, nets=(), layers=(), mode=SHOVE, max_seconds=None):
    """Lay connections anew where that makes them shorter: pb.ShortenTracksResponse. nets: names; all if none given.
    max_seconds: then it stops, after 5 by default, and the message says how far it came."""
    command = pb.ShortenTracks(board=board.document, layers=layers, mode=mode)
    if max_seconds:
        command.max_seconds = max_seconds
    for net in nets:
        command.nets.add(name=net)
    return board.client.send(command, pb.ShortenTracksResponse)


def lengths(board, nets):
    """How long nets are, as the design rules measure it: {name: pb.NetLength}, in nm"""
    command = pb.GetNetLengths(board=board.document)
    for net in nets:
        command.nets.add(name=net)
    return {length.net.name: length for length in board.client.send(command, pb.NetLengthsResponse).lengths}


def match_lengths(board, paths, target=None, tolerance=None, layers=(), max_amplitude=None, min_amplitude=None,
                  spacing=None, single_sided=False, max_seconds=None):
    """Draw out the shorter paths with meanders until all are as long as the longest or the target: pb.MatchLengthsResponse,
    `matched` if all are within the tolerance, by default the skew that the rules allow.

    paths: a net's name each, or the names of nets in a row. Lengths in nm; the last ones are the form of the meanders."""
    command = pb.MatchLengths(layers=layers)
    command.header.document.CopyFrom(board.document)
    command.settings.single_sided = single_sided
    for path in paths:
        added = command.paths.add()
        for net in [path] if isinstance(path, str) else path:
            added.nets.add(name=net)
    for field, value in ((command.target, target), (command.tolerance, tolerance),
                         (command.settings.max_amplitude, max_amplitude), (command.settings.min_amplitude, min_amplitude),
                         (command.settings.min_spacing, spacing)):
        if value is not None:
            field.value_nm = value
    if max_seconds:
        command.max_seconds = max_seconds
    return board.client.send(command, pb.MatchLengthsResponse)


def items_of(anys):
    return [unwrap(a) for a in anys]
