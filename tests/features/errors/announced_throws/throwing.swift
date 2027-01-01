import Foundation

struct Plain: Error { var code = 1 }
enum Kind: Error { case one, two(Int) }
final class Object: Error { let n: Int; init(_ n: Int) { self.n = n } }

@inline(never) func plain() throws { throw Plain() }
@inline(never) func passed() throws { try plain() }
@inline(never) func twice() throws { do { try plain() } catch { throw error } }
@inline(never) func notMine() throws { do { try plain() } catch is Kind { print("no") } }
@inline(never) func converted(_ e: some Error) throws { throw e }
@inline(never) func inside(_ e: any Error) { do { throw e } catch { print(error) } }
@inline(never) func again(_ f: () throws -> Void) rethrows { try f() }
@inline(never) func closure(_ n: Int) -> () throws -> Void { { throw Kind.two(n) } }
struct Fails { @inline(never) init(_ n: Int) throws { if n > 0 { throw Plain(code: n) } } }
@objc protocol Remover { func remove(_ n: Int) throws }
final class Files: NSObject, Remover { func remove(_ n: Int) throws { if n > 0 { throw Plain(code: n) } } }
@inline(never) func fromObjC(_ r: any Remover, _ n: Int) throws { try r.remove(n) }                  // one there, one here
@inline(never) func optional(_ r: any Remover, _ n: Int) -> Bool { (try? r.remove(n)) != nil }

@inline(never) func typed() throws(Kind) { throw .two(3) }
@inline(never) func typedObject() throws(Object) { throw Object(4) }
@inline(never) func typedAny<E: Error>(_ e: E) throws(E) { throw e }
@inline(never) func widened() throws { try typed() }
