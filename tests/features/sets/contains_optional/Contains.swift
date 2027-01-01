func hasWord(_ word: String?) -> Bool {
    Set(["alpha", "beta"]).contains(word)
}

func hasNumber(_ number: Int?) -> Bool {
    Set([10, 20]).contains(number)
}

func hasWordArray(_ word: String?) -> Bool {
    Array(["alpha", "beta"]).contains(word)
}

struct Builder {
    let value: Int
    func step(_ delta: Int) -> Builder {
        Builder(value: value + delta)
    }
}

func deepChain() -> Int {
    Builder(value: 0)
        .step(1).step(1).step(1).step(1).step(1).step(1)
        .step(1).step(1).step(1).step(1).step(1).step(1)
        .step(1).step(1).step(1).step(1).step(1).step(1)
        .step(1).step(1).step(1).step(1).step(1).step(1)
        .value
}
