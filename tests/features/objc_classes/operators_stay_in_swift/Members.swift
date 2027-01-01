import Foundation
infix operator ≠
prefix operator √
postfix operator ′
@objcMembers public class C: NSObject {
    public static func ≠ (a: C, b: C) -> Bool { true }
    public static func == (a: C, b: C) -> Bool { false }
    public static prefix func √ (a: C) -> Int { 3 }
    public static postfix func ′ (a: C) -> Int { 5 }
    public static func plain(a: C) -> Bool { true }
}
public class D: C { public static func ≠ (a: D, b: D) -> Bool { false }; public func own() -> Int { 1 } }
extension D { public static func + (a: D, b: D) -> Int { 9 }; public func more() -> Int { 2 } }
