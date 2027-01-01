import Foundation

@objcMembers class Row: NSObject {
    class var height: Int { 10 }
    class dynamic var width: Int { 1 }
    class func title() -> String { "row" }
    class dynamic func kind() -> String { "plain" }

    func own() -> String {
        let type = Self.self
        return "\(Self.height) \(Self.width) \(Self.title()) \(Self.kind()) \(type.width) \(type.kind())"
    }
}

class TallRow: Row {
    override class var height: Int { 30 }
    override class var width: Int { 3 }
    override class func title() -> String { "tall" }
    override class func kind() -> String { "high" }
}

func summary(_ type: Row.Type) -> String {
    "\(type.height) \(type.width) \(type.title()) \(type.kind())"
}

func summary(of row: Row) -> String {
    let type = type(of: row)
    return "\(type.height) \(type.width) \(type.title()) \(type.kind())"
}
