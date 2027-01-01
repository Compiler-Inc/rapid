import Foundation

final class Teller: NSObject {
    let name: NSString
    init(_ name: String) { self.name = name as NSString }
    @objc func tell() -> NSString { name }
    @objc func add(_ other: NSString) -> NSString { other }
    deinit { print("no teller", name) }
}

struct Question {
    static var telling: Selector { NSSelectorFromString("tell") }
    static var adding: Selector { NSSelectorFromString("add:") }
}
