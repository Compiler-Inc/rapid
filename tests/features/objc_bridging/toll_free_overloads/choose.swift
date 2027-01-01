import Foundation

func one(_ x: NSString) -> String { "NS" }
func one(_ x: CFString) -> String { "CF" }
func any(_ x: CFString) -> String { "CF" }
func any(_ x: Any) -> String { "Any" }
func object(_ x: CFString) -> String { "CF" }
func object(_ x: AnyObject) -> String { "AnyObject" }
func root(_ x: CFString) -> String { "CF" }
func root(_ x: NSObject) -> String { "NSObject" }
func maybe(_ x: CFString) -> String { "CF" }
func maybe(_ x: NSString?) -> String { "NS?" }
func maybeCore(_ x: CFString?) -> String { "CF?" }
func maybeCore(_ x: NSString) -> String { "NS" }
func generic(_ x: CFString) -> String { "CF" }
func generic<T>(_ x: T) -> String { "T" }
func below(_ x: CFString) -> String { "CF" }
func below(_ x: CFMutableString) -> String { "CFMutable" }
func crossed(_ x: CFMutableString) -> String { "CFMutable" }
func crossed(_ x: NSString) -> String { "NS" }
func listed(_ x: [CFString]) -> String { "[CF]" }
func listed(_ x: [Any]) -> String { "[Any]" }
func two(_ x: CFString, _ y: NSString) -> String { "CF NS" }
func two(_ x: NSString, _ y: Any) -> String { "NS Any" }
func returned() -> NSString { "NS" }
func returned() -> CFString { "CF" as CFString }
func text(_ x: CFString) -> String { "CF" }
func text(_ x: String) -> String { "String" }
func bounded(_ x: CFString) -> String { "CF" }
func bounded<T: NSObject>(_ x: T) -> String { "T: NSObject" }
func hashed(_ x: CFString) -> String { "CF" }
func hashed(_ x: AnyHashable?) -> String { "AnyHashable?" }
func many(_ x: CFString...) -> String { "CF..." }
func many(_ x: NSString...) -> String { "NS..." }

struct Face {
    let made: String
    init(_ x: CFString) { made = "CF" }
    init(_ x: Int) { made = "Int" }
    init(_ x: Any?) { made = "Any?" }
}
