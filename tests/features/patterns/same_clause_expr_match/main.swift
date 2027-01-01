func describe(_ first: String?, _ second: String?) -> String {
    let name = first
    switch (name, second) {
    case (.some(let name), .some(name)):
        return "same:\(name)"
    case (.some(let name), .some(let other)):
        return "diff:\(name):\(other)"
    case (.some(let name), .none):
        return "first:\(name)"
    case (.none, .some(let other)):
        return "second:\(other)"
    case (.none, .none):
        return "empty"
    }
}

print(describe("a", "a"))
print(describe("a", "b"))
print(describe("a", nil))
print(describe(nil, "b"))
print(describe(nil, nil))
