struct RawTag {
    let text: String
}

extension String {
    init?(validated tag: RawTag) {
        if tag.text.isEmpty { return nil }
        self = tag.text
    }
}

func matches<T: Equatable>(
    _ lhs: @autoclosure () throws -> T,
    _ rhs: @autoclosure () throws -> T
) rethrows -> Bool {
    try lhs() == rhs()
}

func matchesPlain<T: Equatable>(_ lhs: T, _ rhs: T) -> Bool {
    lhs == rhs
}

func run() {
    print(matches("alpha", String(validated: RawTag(text: "alpha"))))
    print(matches("alpha", String(validated: RawTag(text: ""))))
    print(matchesPlain("beta", String(validated: RawTag(text: "beta"))))
    print(matchesPlain("beta", String(validated: RawTag(text: "gamma"))))
}
