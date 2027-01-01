protocol Room { var seats: Int { get } }

struct Hall: Room { var seats: Int }

class Board {
    var log: [String] = []

    /// The parameter hides the type's own Self.
    func on<`Self`>(_ room: `Self`, _ change: (`Self`, Int) -> Void) where `Self`: Room {
        log.append("\(`Self`.self) \(room.seats)")
        change(room, room.seats * 2)
    }

    func pair<`Self`>(_ value: `Self`) -> (`Self`, String) {
        let kept: [`Self`] = [value]
        return (kept[0], "\(type(of: self))")
    }

    func same() -> Self { self }
}

final class WideBoard: Board {}

extension Hall {
    func swap<`Self`>(_ other: `Self`) -> `Self` { other }
}
