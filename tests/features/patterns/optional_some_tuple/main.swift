typealias Pair = (Int, String?)

func pick(_ first: Pair?, _ second: Pair?) -> Int {
    switch (first, second) {
    case (.some(let a), .some(let b)):
        return a.0 + b.0
    case (.some(let a), .none):
        return a.0
    case (.none, .some(let b)):
        return b.0
    case (.none, .none):
        return 0
    }
}

print(pick((3, "a"), (4, nil)))
print(pick((5, nil), nil))
print(pick(nil, (7, "b")))
print(pick(nil, nil))
