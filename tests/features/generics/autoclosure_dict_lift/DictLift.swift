import Foundation

private func checkPair<T, U>(_ lhs: T, _ op: (T, () -> U) -> Bool, _ rhs: @autoclosure () -> U) -> Bool {
    withoutActuallyEscaping(rhs) { op(lhs, $0) }
}

func runAutoclosureDictLift() -> [Bool] {
    let d: NSDictionary? = ["a": 1]
    return [
        checkPair(d, { $0 == $1() }, ["a": 1]),
        checkPair(d, { $0 == $1() }, ["a": 2]),
    ]
}
