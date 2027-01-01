import Foundation

protocol ByteBag: Collection where Element == UInt8 {}
extension Array: ByteBag where Element == UInt8 {}

func countBag<D: ByteBag>(_ d: D) -> Int {
    d.reduce(0) { $0 + Int($1) }
}

func countData<D: DataProtocol>(_ d: D) -> Int {
    d.count
}

func checkConditionalArray() -> String {
    let a = countBag([1, 2, 3])
    let b = countBag(Array(repeating: 2, count: 4))
    let c = countData([1, 2, 3, 4])
    let d = countData(Array(repeating: 0, count: 12))
    return "\(a) \(b) \(c) \(d)"
}
