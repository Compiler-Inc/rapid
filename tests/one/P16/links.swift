// Compiled by swiftc; links.c compares who may see its symbols with sym_link.c. Everything is reachable, so that nothing is left out.
import Foundation

open class Open {
    public init() {}
    private init(hidden: Int) {}
    private convenience init(other: Int) { self.init(hidden: other) }
    open func openMethod() {}
    public func pubMethod(_ x: Int = 3) {}
    func intMethod(_ x: Int = 3) {}
    private func priMethod() {}
    private func priAsync() async {}
    private class func priClass() {}
    private static func priStatic() {}
    private final func priFinal() {}
    var intStored = 1
    private var priStored = 2
    private static var priShared = 3
    @objc open func openObjc() {}
    @objc dynamic private func priDynamic() {}
    public func use() { priMethod(); priFinal(); Open.priStatic(); Open.priShared += 1; _ = Open(other: 1) }
}
open class Under: Open {
    public override init() { super.init() }
    override func intMethod(_ x: Int = 4) {}
}
extension Open {
    func intAdded() {}
    private func priAdded() {}
    public func pubAdded() { priAdded() }
    @objc func intMessage() {}
    @objc private func priMessage() {}
}
public extension Open {
    func viaExtension() {}
    internal func viaLess() {}
}
public class Pub {
    private init(hidden: Int) {}
    required init(needed: Int) {}
    private func priMethod() {}
    public private(set) var narrow = 1
    private var priStored = 2
    fileprivate struct In { var a = 1; func f() {} }
    public func use() { print(In().a); In().f(); _ = Pub(hidden: 1); priMethod() }
}
public final class PubFinal {
    private var priStored = 2
    private init(hidden: Int) {}
    private func priMethod() {}
    var intStored = 1
    public func use() { priMethod(); priStored += 1; _ = PubFinal(hidden: 1) }
}
class Int0 {
    private var priStored = 2
    private func priMethod() {}
    func intMethod(_ x: Int = 1) { priMethod(); priStored += 1 }
}
fileprivate class Fil { var stored = 1; func method() {} }
public func useFil() { let f = Fil(); f.stored += 1; f.method() }
public actor Act { public init() {}; private func priMethod() {}; func intMethod() { priMethod() } }

public struct Value: Equatable, IntProto, Wanted {
    public var pubStored = 1
    var intStored = 2
    private var priStored = 3
    public static var pubShared = [1]
    static var intShared = [1]
    public init() {}
    public func want() {}
    func need() {}
}
struct IntValue: Wanted { func want() {} }
@frozen public struct Frozen {
    private var priStored: Int = { 2 }()
    public var pubStored = 3
    public init() {}
}
public enum Cases { case one(Int), two; public struct Inner { public var x = 1 } }

public protocol Wanted { associatedtype A = Int; func want() }
protocol IntProto { func need() }
fileprivate protocol FilProto { func only() }
extension Value: FilProto { fileprivate func only() {} }
extension Wanted {
    public func pubDefault() {}
    func intDefault() {}
}
extension Array: IntProto { func need() {} }
extension Int { public func pubAdded() {}; func intAdded() {}; static var intShared = 4 }

@usableFromInline struct Usable {
    public var pubStored = 1
    public func pubMethod(_ x: Int = 3) {}
    func intMethod(_ x: Int = 4) {}
    @usableFromInline func ufiMethod(_ x: Int = 5) {}
    @usableFromInline init() {}
}
@usableFromInline class UsableClass {
    private func priMethod() {}
    public func pubMethod() { priMethod() }
    func intMethod() {}
}
@usableFromInline var ufiGlobal = 3
@usableFromInline protocol UsableProto { func need() }

public func pubFunc(_ x: Int = Int.random(in: 0..<3)) -> Int {
    func local() -> Int { x * 2 }
    struct Local { var a = 1; func f() -> Int { a } }
    return local() + Local().f()
}
func intFunc(_ x: Int = Int.random(in: 0..<3)) -> Int { x }
private func priFunc(_ x: Int = Int.random(in: 0..<3)) -> Int { x }
public func usePri() -> Int { priFunc() + priGlobal }
public var pubGlobal = 5
var intGlobal = 5
private var priGlobal = Int.random(in: 0..<3)
public let pubLazy = String(repeating: "a", count: 3)
public var pubComputed: Int { get { 1 } set {} }
public func pubSome() -> some Equatable { 3 }

@inlinable public func inlFunc(_ x: Int, _ y: Int = 3) -> Int {
    func local() -> Int { x }
    return local()
}
@_alwaysEmitIntoClient public func aeiFunc(_ x: Int = 3) -> Int { x }
@_alwaysEmitIntoClient func aeiInt() {}
struct HasAei { @_alwaysEmitIntoClient func aei() {} }
@_transparent public func traFunc() {}
@_transparent func traInt() {}
@backDeployed(before: iOS 26) public func bacFunc() {}
@_cdecl("cdecl_pub") public func cdePub(_ x: Int32) -> Int32 { x }
@_silgen_name("silgen_int") func silInt() {}
@_silgen_name("silgen_pub") public func silPub() {}
package func pacFunc(_ x: Int = 3) -> Int { x }
package class PacClass { package init() {}; private func priMethod() {}; package func pacMethod() { priMethod() } }
