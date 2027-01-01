class Box: CustomStringConvertible {
    let tag: String
    init(_ tag: String) { self.tag = tag }
    var description: String { "Box(\(tag))" }
}

protocol P {
    associatedtype PO: AnyObject
    static func format(_ object: PO) -> String
}

struct S {
    var picked = ""
    mutating func append<T>(_ value: T) { picked = "generic" }
    mutating func append<T: CustomStringConvertible>(_ value: T) { picked = "csc" }
}

extension P {
    static func format(_ object: PO) -> String {
        var s = S()
        s.append(object)
        return "\(s.picked): \(object)"
    }
}

struct Holder: P {
    typealias PO = Box
}

print(Holder.format(Box("ok")))
