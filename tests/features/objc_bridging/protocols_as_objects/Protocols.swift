import Foundation

@objc protocol Named { var name: String { get } }
@objc(ShownInObjC) protocol Shown: NSObjectProtocol { func show() }

func object(_ which: Int) -> AnyObject {
    switch which {
    case 0: return NSObjectProtocol.self as AnyObject
    case 1: return Named.self as AnyObject
    case 2: return Shown.self as AnyObject
    default: return NSObject.self as AnyObject
    }
}
final class Screen: NSObject, Shown, Named {
    func show() { print("shown") }
    var name: String { "screen" }
}
func known(_ x: AnyObject, by names: [String]) -> [Bool] {
    names.map { name in objc_getProtocol(name).map { $0 === x } ?? false }
}
func identifiers() -> Bool { ObjectIdentifier(NSObjectProtocol.self as AnyObject) == ObjectIdentifier(objc_getProtocol("NSObject")!) }
func told(_ text: String) -> NSObjectProtocol.Protocol {
    print(text)
    return NSObjectProtocol.self
}
