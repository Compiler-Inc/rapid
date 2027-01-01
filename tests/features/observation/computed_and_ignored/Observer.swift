import Observation

func observed(_ label: String, _ read: () -> String) -> String {
    return withObservationTracking(read, onChange: {
        print("  \(label) changed")
    })
}

func watch(_ room: Room) {
    print(observed("area") { "area \(room.area)" })
    print(observed("light") { "light \(room.brightness)" })
    print(observed("visits") { "visits \(room.visits)" })
    print(observed("log") { "log \(room.log)" })
}
