public protocol Countable: AnyObject { func count(_ value: UInt64) -> UInt64 }
public protocol Other: AnyObject { func other(_ value: UInt64) -> UInt64 }

final class Counter: Countable, Other {
    let tag: UInt64
    init(_ tag: UInt64) { self.tag = tag }
    func count(_ value: UInt64) -> UInt64 { tag &+ value }
    func other(_ value: UInt64) -> UInt64 { tag &* 17 ^ value }
}

struct Fault: Error { let code: UInt64 }
actor Worker {}

@_silgen_name("count_host")
@inline(never)
public func countHost(_ p: any Countable, _ n: UInt64) -> UInt64 { p.count(n) }
@_silgen_name("mixed_host")
@inline(never)
public func mixedHost(_ p: any Countable & Other, _ n: UInt64) -> UInt64 {
    p.count(n) &- p.other(n)
}
@_silgen_name("error_host")
@inline(never)
public func errorHost(_ p: any Error, _ n: UInt64) -> UInt64 { (p as! Fault).code ^ n }
@_silgen_name("actor_host")
@inline(never)
public func actorHost(_ p: any Actor, _ n: UInt64) -> UInt64 {
    withExtendedLifetime(p.unownedExecutor) { n ^ UInt64(UInt(bitPattern: ObjectIdentifier(p))) }
}

@_silgen_name("count_relay")
func countRelay(_ p: any Countable, _ n: UInt64) -> UInt64
@_silgen_name("mixed_relay")
func mixedRelay(_ p: any Countable & Other, _ n: UInt64) -> UInt64
@_silgen_name("error_relay")
func errorRelay(_ p: any Error, _ n: UInt64) -> UInt64
@_silgen_name("actor_relay")
func actorRelay(_ p: any Actor, _ n: UInt64) -> UInt64

@main
enum Probes {
    static func main() {
        let worker = Worker()
        for i in 0..<512 {
            let n = UInt64(i) &* 0xf993_ff43_0a4c_2727
            let object = Counter(n ^ 0x3fc2)
            let fault = Fault(code: n &+ 0x420)
            precondition(countRelay(object, n) == countHost(object, n))
            precondition(mixedRelay(object, n) == mixedHost(object, n))
            precondition(errorRelay(fault, n) == errorHost(fault, n))
            precondition(actorRelay(worker, n) == actorHost(worker, n))
        }
        print("P29 class-bound protocols, composition, actors and errors passed")
    }
}
