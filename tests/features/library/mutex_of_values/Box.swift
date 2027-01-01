import Synchronization

final class Box: Sendable {
    let names = Mutex<[String]>([])
    let count: Mutex<Int>
    init(_ n: Int) { count = Mutex(n) }
    func add(_ s: String) -> Int {
        count.withLock { $0 += s.count }
        return names.withLock { $0.append(s); return $0.count }
    }
    func tries() -> Int? { count.withLockIfAvailable { $0 } }
}
final class Kept<T: Sendable>: Sendable { let value: Mutex<T?>; init(_ t: T?) { value = Mutex(t) }; func take() -> T? { value.withLock { let v = $0; $0 = nil; return v } } }
