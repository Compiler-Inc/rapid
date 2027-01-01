let rules = signupRules()
print(rules.map { $0.name })
print(runRules(rules, on: Signup(nickname: "robin", age: 34, deposit: 10)))
for problem in runRules(rules, on: Signup(nickname: "a very long nickname", age: -7, deposit: 2.25)) {
    print(problem)
}
let words = [LengthRule(allowed: 1...3).erased(), FloorRule(floor: "m").erased()]
print(runRules(words, on: "kite"), runRules(words, on: "sea"))
print(words[1].erased().name)
