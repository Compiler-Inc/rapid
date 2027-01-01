import Darwin
import Dispatch

/* Actors with their own executor, one from the runtime, the main one, and none. */
final class Queue: SerialExecutor {
    let queue = DispatchQueue(label: "own")
    func enqueue(_ job: consuming ExecutorJob) {
        let job = UnownedJob(job)
        queue.async { job.runSynchronously(on: self.asUnownedSerialExecutor()) }
    }
    func asUnownedSerialExecutor() -> UnownedSerialExecutor { UnownedSerialExecutor(ordinary: self) }
}
public protocol Apart { func apart() -> Int }
public protocol Named: Actor { func name() -> Int }
public protocol Deep: Apart, Named { func deep() -> Int }
public actor Own: Deep {
    public func name() -> Int { 1 }
    public func deep() -> Int { 2 }
    nonisolated public func apart() -> Int { 3 }
    private let executor = Queue()
    nonisolated public var unownedExecutor: UnownedSerialExecutor { executor.asUnownedSerialExecutor() }
    func borrow(_ n: Int64) async -> (Int64, Bool) { (await hopBorrowed(n), here(self)) }
    func closure() -> @isolated(any) () -> Void { { self.touch() } }
    func touch() {}
}
actor Other: Deep {
    func name() -> Int { 4 }
    func deep() -> Int { 5 }
    nonisolated func apart() -> Int { 6 }
    func borrow(_ n: Int64) async -> (Int64, Bool) { (await hopBorrowed(n), here(self)) }
    func closure() -> @isolated(any) () -> Void { { self.touch() } }
    func touch() {}
}

/* The library declares these two for itself. An executor is two words; of the second result only the first word counts. */
func runtime(_ name: String) -> UnsafeMutableRawPointer { dlsym(UnsafeMutableRawPointer(bitPattern: -2), name)! }
let isCurrentWords = unsafeBitCast(runtime("swift_task_isCurrentExecutorWithFlags"), to: (@convention(c) (UInt, UInt, UInt) -> Bool).self)
let currentObject = unsafeBitCast(runtime("swift_task_getCurrentExecutor"), to: (@convention(c) () -> UInt).self)
func isCurrent(_ e: UnownedSerialExecutor) -> Bool {
    let words = unsafeBitCast(e, to: (UInt, UInt).self)
    return isCurrentWords(words.0, words.1, 0)
}

nonisolated(unsafe) var bad = 0, seen = 0
func check(_ ok: Bool, _ what: @autoclosure () -> String) {
    seen += 1
    if !ok { bad += 1; print("FAIL", what()) }
}
func here(_ a: (any Actor)?) -> Bool {
    if let a { return isCurrent(a.unownedExecutor) }
    return currentObject() == 0
}
@_silgen_name("m_at") func at(_ a: (any Actor)?, _ step: Int64) { check(here(a), "step \(step) of \(String(describing: a))") }
@_silgen_name("m_other") func atOther(_ a: Other) { check(here(a), "other") }
@_silgen_name("m_named") func atNamed(_ a: any Named) { check(here(a), "named \(a)") }
@_silgen_name("m_deep") func atDeep(_ a: any Deep) { check(here(a), "deep \(a)") }
@_silgen_name("m_both") func atBoth(_ a: any Own & Apart) { check(here(a), "both") }
@_silgen_name("m_own") func atOwn(_ a: Own) { check(here(a), "own") }
@_silgen_name("m_current") func current(_ e: UnownedSerialExecutor) -> Bool { isCurrent(e) }
@_silgen_name("m_pause") nonisolated func pause(_ n: Int64) async { await Task.yield(); check(here(nil), "pause") }
@_silgen_name("m_borrowed") nonisolated(nonsending) func borrowed(_ n: Int64) async -> Int64 {
    check(here(#isolation), "borrowed \(n)")
    return n * 3 + 1
}

@_silgen_name("hop_visit") func hopVisit(_ a: (any Actor)?, _ b: (any Actor)?) async
@_silgen_name("hop_pair") func hopPair(_ a: (any Actor)?) async
@_silgen_name("hop_here") func hopHere(_ a: (any Actor)?) -> Bool
@_silgen_name("hop_isolated") func hopIsolated(_ f: @escaping @isolated(any) () -> Void) async
@_silgen_name("hop_other") func hopOther(_ a: Other) async
@_silgen_name("hop_named") func hopNamed(_ a: any Named) async
@_silgen_name("hop_deep") func hopDeep(_ a: any Deep) async
@_silgen_name("hop_both") func hopBoth(_ a: any Own & Apart) async
@_silgen_name("hop_own") func hopOwn(_ a: Own) async
@_silgen_name("hop_call") func hopCall(_ a: (any Actor)?, _ f: (Int64) async -> Int64, _ n: Int64) async -> Int64
@_silgen_name("hop_borrowed") nonisolated(nonsending) func hopBorrowed(_ n: Int64) async -> Int64

func nowhere() {}
@MainActor func onMain() {}

@main enum Main {
    static func main() async {
        let own = Own(), other = Other()
        let all: [(any Actor)?] = [nil, MainActor.shared, own, other]
        for _ in 0..<50 {
            for a in all {
                for b in all { await hopVisit(a, b) }
                await hopPair(a)
                let captured = Int64(seen)
                let sum = await hopCall(a, { await Task.yield(); return $0 + captured }, 11)
                check(sum == 11 + 2 * captured, "closure \(sum)")
            }
            check(hopHere(MainActor.shared) && !hopHere(other) && !hopHere(own), "synchronous")
            await hopOther(other)
            await hopNamed(own); await hopNamed(other)
            await hopDeep(own); await hopDeep(other)
            await hopBoth(own); await hopOwn(own)
            await hopIsolated(nowhere)
            await hopIsolated(onMain)
            await hopIsolated(await own.closure())
            await hopIsolated(await other.closure())
            let main = await hopBorrowed(5)
            check(main == 49 && here(MainActor.shared), "borrowed by the main actor")
            let (n, still) = await own.borrow(7), (m, too) = await other.borrow(9)
            check(n == 67 && still && m == 85 && too, "borrowed \(n) \(still) \(m) \(too)")
        }
        print(bad == 0 ? "hops: \(seen) checks" : "hops: \(bad) of \(seen) checks failed")
    }
}
