func helper() -> Int { 7 }
private func onlyHere() -> Int { 8 }
public struct Box {
    public init() {}
    func inner() -> Int { 1 }
    private func own() -> Int { 2 }
    fileprivate var part: Int { 3 }
}
struct Item {}
public enum Space { struct Item {} }
