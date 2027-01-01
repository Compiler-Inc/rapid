struct Room { let id: Int; let name: String }

/// One operand of `!=` is an optional, the other is not.
func apart(_ rooms: [Room]) -> [String] {
    var out: [String] = []
    for room in rooms where room.id != rooms.last?.id { out.append(room.name) }
    let name: String? = rooms.first?.name
    if "hall" != name { out.append("not the hall") }
    if name != "hall" { out.append("still not") }
    return out
}
