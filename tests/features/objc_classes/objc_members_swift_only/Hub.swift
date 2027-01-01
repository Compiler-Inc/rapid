import Foundation

public class Own {
    public let tag: Int
    public init(_ tag: Int) { self.tag = tag }
}

public struct St {
    public let n: Int
    public init(_ n: Int) { self.n = n }
}

public enum PlainEnum: Int { case a = 1, b = 2 }
@objc public enum ObjcEnum: Int { case x = 10, y = 20 }

public protocol SwiftProto { func val() -> Int }
@objc public protocol ObjcProto { func ping() -> Int }

public struct MyErr: Error { public init() {} }

@objcMembers public class Hub: NSObject {
    public var objcInt: Int = 7
    public let objcStr: String = "ok"
    public var optInt: Int? = 42
    public var optBool: Bool? = true
    public var optEnum: ObjcEnum? = .x
    public var optOptStr: String?? = nil
    public var swiftStruct: St = St(3)
    public var swiftOwn: Own? = nil
    public weak var weakOwn: Own? = nil
    public var tupleProp: (Int, String) = (1, "t")
    public var throwingProp: Int { get throws { 9 } }
    private var privInt: Int = 1
    @nonobjc public var markedNonObjc: Int = 2

    public func takeObjc(_ a: Int, _ b: String?) -> String { "\(a):\(b ?? "-")" }
    public func takeObjcEnum(_ e: ObjcEnum) -> Int { e.rawValue }
    public func takeObjcProto(_ p: ObjcProto) -> Int { p.ping() }
    public func takeArr(_ xs: [Int]) -> Int { xs.count }
    public func takeClosure(_ f: (Int) -> String) -> String { f(5) }
    public func takeOptClosure(_ f: (() -> Void)?) -> Bool { f != nil }
    public func takeMeta(_ m: NSObject.Type) -> String { NSStringFromClass(m) }
    public func takeProtoMeta(_ m: ObjcProto.Type) -> Bool { true }
    public func takeAnyClass(_ m: AnyClass) -> Bool { true }
    public func throwsVoid() throws {}
    public func throwsStr() throws -> String { "ok" }
    public func asyncVoid() async {}
    public func asyncThrowsInt() async throws -> Int { 5 }
    public static func staticShown() -> Int { 11 }
    public class func classShown() -> Int { 12 }
    public final func finalShown() -> Int { 13 }

    public func swiftOwnArg(_ x: Own) -> Int { x.tag }
    public func swiftStructArg(_ x: St) -> Int { x.n }
    public func swiftEnumArg(_ x: PlainEnum) -> Int { x.rawValue }
    public func swiftProtoArg(_ x: SwiftProto) -> Int { x.val() }
    public func swiftOptIntArg(_ x: Int?) -> Int { x ?? -1 }
    public func swiftArrStructArg(_ xs: [St]) -> Int { xs.count }
    public func swiftArrOptIntArg(_ xs: [Int?]) -> Int { xs.count }
    public func swiftArrOwnOptArg(_ xs: [Own]?) -> Int { xs?.count ?? 0 }
    public func swiftDictStructArg(_ d: [Int: St]) -> Int { d.count }
    public func swiftClosureStruct(_ f: (St) -> Void) { f(St(1)) }
    public func swiftClosureAsync(_ f: @Sendable () async -> Void) {}
    public func swiftClosureThrows(_ f: () throws -> Void) {}
    public func swiftOwnMeta(_ m: Own.Type) -> Bool { true }
    public func swiftPtrStruct(_ p: UnsafeMutablePointer<St>) -> Int { p.pointee.n }
    public func swiftInout(_ x: inout Int) { x += 1 }
    public func swiftVariadic(_ xs: Int...) -> Int { xs.count }
    public func swiftThrowsInt() throws -> Int { 1 }
    public func swiftThrowsBool() throws -> Bool { true }
    public func swiftThrowsOptStr() throws -> String? { "s" }
    public func swiftThrowsOwn() throws -> Own { Own(9) }
    public func swiftThrowsTyped() throws(MyErr) {}
    public func swiftAsyncStruct() async -> St { St(4) }
    public func swiftOpaqueArg(_ x: some ObjcProto) -> Int { x.ping() }
    public func swiftGeneric<T>(_ x: T) -> T { x }
    public func swiftTupleRet() -> (Int, Int) { (2, 3) }
    public subscript(a: Int, b: Int) -> Int { a + b }
    public subscript(st: St) -> Int { st.n }
    public subscript(idx: Int) -> St { St(idx) }
    public subscript(throwing i: Int) -> Int { get throws { i } }
    fileprivate func fileprivFn() {}
    private func privFn() {}
    @nonobjc public func nonobjcFn() -> Int { 99 }
}

public extension Hub {
    func extShown() -> Int { 21 }
    func extSwiftOnly(_ x: St) -> Int { x.n }
    func extOptInt(_ x: Int?) -> Int { x ?? 0 }
}

public class SubHub: Hub {
    public func subShown() -> Int { 31 }
    public func subSwiftOnly(_ x: Own) -> Int { x.tag }
}

public extension SubHub {
    func subExtShown() -> Int { 41 }
    func subExtSwiftOnly(_ x: Int?) -> Int { x ?? 0 }
}
