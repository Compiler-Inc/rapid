import CoreFoundation
import CoreGraphics

/// A header can name a function without arguments as a static property: `getter:CGColor.typeID()`.
/// Reading it calls the function; the symbol is code and not a variable.
struct Kind: Equatable {
    var name: String
    var id: CFTypeID
    func holds(_ value: CFTypeRef) -> Bool { CFGetTypeID(value) == id }
}

let kindOfColor = Kind(name: "color", id: CGColor.typeID)

enum Kinds {
    static let all = [kindOfColor, Kind(name: "path", id: CGPath.typeID), Kind(name: "space", id: CGColorSpace.typeID), Kind(name: "image", id: CGImage.typeID)]
    static func name(of value: CFTypeRef) -> String { all.first { $0.holds(value) }?.name ?? "unknown" }
}

func same<T: Equatable>(_ a: T, _ b: @autoclosure () -> T) -> Bool { a == b() }

func isColor(_ value: CFTypeRef) -> Bool {
    switch CFGetTypeID(value) {
    case CGColor.typeID: true
    default: false
    }
}

func reads() -> [Bool] {
    let later = { CGColorSpace.typeID }
    var sum: CFTypeID = 0
    for _ in 0..<3 { sum += CGPath.typeID }
    return [same(CGColor.typeID, CGColor.typeID), later() == CGColorSpace.typeID, later() == CGPath.typeID, sum == 3 * CGPath.typeID]
}
