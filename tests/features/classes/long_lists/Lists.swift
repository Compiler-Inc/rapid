/// Classes with one stored optional of their own type: lists, however the link is written.

nonisolated(unsafe) var gone = 0
nonisolated(unsafe) var trail: [String] = []

struct Mark {
    final class Tag {
        let name: String
        init(_ name: String) { self.name = name }
        deinit { trail.append(name) }
    }
    let tag: Tag
    init(_ name: String) { tag = Tag(name) }
}

final class Link {
    var next: Link?
    let id: Int
    init(_ id: Int, _ next: Link?) { self.id = id; self.next = next }
    deinit { gone += 1 }
}

class Silent {
    let next: Silent?
    init(_ next: Silent?) { self.next = next }
}

class Watched {
    var next: Watched! { didSet { changes += 1 } }
    var changes = 0
    weak var back: Watched?
    unowned(unsafe) var owner: Watched?
    deinit { gone += 1 }
}

class Holder<Value> {
    var next: Holder<Value>?
    var value: Value
    init(_ value: Value) { self.value = value }
    deinit { gone += 1 }

    final class Inner {
        var next: Inner?
        deinit { gone += 1 }
    }
}

enum Space {
    final class Point {
        typealias Me = Point
        var next: Optional<Space.Me2>
        init(_ next: Me?) { self.next = next }
        deinit { gone += 1 }
    }
    typealias Me2 = Point
}

actor Station {
    var next: Station?
    init(_ next: Station?) { self.next = next }
    deinit { gone += 1 }
}

class Base {
    var name = Mark("name of a base")
    deinit { gone += 1 }
}

class Wagon: Base {
    var load: [Int] = []
    var next: Wagon?
    var last = Mark("last of a wagon")
    deinit { gone += 1 }
}

final class SleepingCar: Wagon {
    var beds = Mark("beds")
}
