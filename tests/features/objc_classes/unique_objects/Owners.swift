import Foundation

class Counted: NSObject {
    var number = 1
}

class Native {
    var number = 1
}

/// A value that copies what it holds only if somebody else holds it too.
struct Copied {
    private(set) var object = Counted()
    private(set) var copies = 0

    mutating func change(_ body: (Counted) -> Void) {
        if !isKnownUniquelyReferenced(&object) {
            let new = Counted()
            new.number = object.number
            object = new
            copies += 1
        }
        body(object)
    }
}
