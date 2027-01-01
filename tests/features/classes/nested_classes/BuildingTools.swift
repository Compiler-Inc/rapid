func install(_ label: String, watts: Double, in room: Building.Room) -> Building.Room.Fixture {
    let fixture = Building.Room.Fixture(label: label, watts: watts)
    room.fixtures.append(fixture)
    return fixture
}

func describe(_ building: Building) -> String {
    var text = "\(building.address.street) \(building.address.house)"
    for room in building.rooms {
        text += " | \(room.number): \(room.fixtures.count) \(room.watts)"
    }
    return text
}

extension Building {
    final class Inspector {
        var visits = 0

        func brightest(in building: Building) -> Room? {
            visits += building.rooms.count
            var best: Room?
            for room in building.rooms where room.watts > (best?.watts ?? 0) {
                best = room
            }
            return best
        }
    }
}
