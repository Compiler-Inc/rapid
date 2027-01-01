import Foundation

struct Holder {
    var core: CFString
    var maybe: CFString?
    init(_ x: NSString) {
        core = x
        maybe = x
    }
    mutating func change(_ x: NSMutableString) {
        core = x
        maybe = x
    }
}

func pick(_ c: Bool, _ x: NSString, _ y: CFString) -> CFString { c ? x : y }
func later(_ x: NSString) -> () -> CFString { { x } }
func list(_ x: [NSString]) -> [CFString] { x }
func listBack(_ x: [CFString]) -> [NSString] { x }
func table(_ x: [CFString: NSString]) -> [NSString: CFString] { x }
func unique(_ x: Set<NSString>) -> Set<CFString> { x }
func rest(_ x: NSString...) -> Int { x.reduce(0) { $0 + $1.length } }
func count(_ x: CFString) -> Int { rest(x, x) }
func same(_ x: NSString, _ y: CFString) -> Bool { x === y }
func typed<T: NSString>(_ type: T.Type, _ x: T) -> Int { x.length }
func size(_ x: CFString) -> Int { typed(NSString.self, x) }
func cLength(_ x: NSString) -> Int { CFStringGetLength(x) }
func joined(_ x: NSAttributedString) -> Int { CFAttributedStringGetLength(x) }
