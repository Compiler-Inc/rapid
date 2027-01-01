func evaluate(_ rules: [Rule], number: Int, word: String) -> [String] {
    var result: [String] = []
    for rule in rules where rule.test(number, word) {
        let extra = rule.onMatch?() ?? "plain"
        result.append("\(rule.name) \(rule.weight) \(rule.score) \(extra)")
    }
    return result
}

func standardRules(limit: Int) -> [Rule] {
    let long = Rule(name: "long", weight: -7, test: { $1.count > limit }, score: 1.25, onMatch: nil)
    var big = long
    big.test = { number, _ in number > limit * 10 }
    big.onMatch = { "limit \(limit)" }
    big.score = 99.5
    return [long, big]
}

func rounded(_ formatter: Formatter) -> Formatter {
    var copy = formatter
    let old = formatter.body
    copy.body = { "~" + old($0 + 0.5) }
    copy.close = ")"
    return copy
}
