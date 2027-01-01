protocol Rule {
    func score() -> Int
}

struct FixedRule: Rule {
    let value: Int
    func score() -> Int { value }
}

struct TaggedRule<Inner: Rule>: Rule {
    let inner: Inner
    func score() -> Int { inner.score() + 1 }
}

struct AnyRule: Rule {
    let rule: any Rule
    init(_ rule: some Rule) { self.rule = rule }
    func score() -> Int { rule.score() }
}

func wrapAnyRule(_ item: AnyRule) -> AnyRule {
    func unwrapAndTag(rule: some Rule) -> some Rule {
        TaggedRule(inner: rule)
    }
    let tagged = unwrapAndTag(rule: item.rule)
    return AnyRule(tagged)
}
