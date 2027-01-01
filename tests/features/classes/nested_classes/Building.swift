final class Building {
    final class Room {
        let number: Int
        var fixtures: [Fixture] = []

        init(number: Int) {
            self.number = number
        }

        final class Fixture {
            let label: String
            var watts: Double

            init(label: String, watts: Double) {
                self.label = label
                self.watts = watts
            }
        }

        var watts: Double {
            var sum = 0.0
            for fixture in fixtures {
                sum += fixture.watts
            }
            return sum
        }
    }

    struct Address {
        var street: String
        var house: Int16
    }

    var address: Address
    private(set) var rooms: [Room] = []

    init(address: Address) {
        self.address = address
    }

    func addRoom(_ number: Int) -> Room {
        let room = Room(number: number)
        rooms.append(room)
        return room
    }
}
