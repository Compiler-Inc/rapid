let rules = standardRules(limit: 4)
print(evaluate(rules, number: 41, word: "sea"))
print(evaluate(rules, number: 40, word: "seaside"))
print(evaluate(rules, number: 400, word: "seaside"))
var custom = rules[0]
custom.test = { number, word in number == word.count }
custom.onMatch = { "custom" }
print(evaluate([custom] + rules, number: 3, word: "sea"), rules[0].onMatch == nil)
let plain = Formatter()
print(plain.callAll([1, -2.5]))
print(rounded(plain).callAll([1, -2.5]))
print(rounded(rounded(Formatter(open: "[", close: "|"))).callAll([7]))
