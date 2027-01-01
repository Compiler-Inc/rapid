import Foundation
infix operator ≠
prefix operator √
infix operator •
@objcMembers public class C: NSObject {
    public static func ≠ (a: C, b: C) -> Bool { true }
    public static func == (a: C, b: C) -> Bool { false }
    public static func • (a: C, b: C) -> Int { 7 }
    public static prefix func √ (a: C) -> Int { 3 }
    public static func plain(a: C) -> Bool { true }
    public func größe() -> Int { 1 }
    public func 名前() -> Int { 2 }
    public func `is`() -> Int { 3 }
}
