protocol BoxValue {
    func matches(_ other: BoxValue) -> Bool
}

extension Array: BoxValue {}
extension Dictionary: BoxValue {}
extension String: BoxValue {}
extension Int: BoxValue {}

extension BoxValue {
    func matches(_ other: BoxValue) -> Bool {
        switch self {
        case let lhs as [BoxValue]:
            guard let rhs = other as? [BoxValue], lhs.count == rhs.count else { return false }
            for (idx, value) in lhs.enumerated() {
                if !rhs[idx].matches(value) { return false }
            }
            return true
        case let lhs as [String: BoxValue]:
            guard let rhs = other as? [String: BoxValue], lhs.count == rhs.count else { return false }
            for (key, value) in lhs {
                guard let rhsValue = rhs[key], rhsValue.matches(value) else { return false }
            }
            return true
        case let lhs as String:
            return lhs == (other as? String)
        case let lhs as Int:
            return lhs == (other as? Int)
        default:
            return false
        }
    }
}

let a: [BoxValue] = [1, "hi", ["k": 2]]
let b: [BoxValue] = [1, "hi", ["k": 2]]
let c: [BoxValue] = [1, "hi", ["k": 3]]
let d: [String: BoxValue] = ["x": 10, "y": ["z": "ok"]]
let e: [String: BoxValue] = ["x": 10, "y": ["z": "ok"]]
print(a.matches(b))
print(a.matches(c))
print(d.matches(e))
print(a.matches(d))
