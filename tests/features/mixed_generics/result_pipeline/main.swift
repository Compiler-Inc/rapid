let stage = pricing(limit: 40, unit: 2.25)
for input in ["nails 12", "", "bolts 41", "hinges", "long list of things", "screws -3"] {
    print(outcome(input, through: stage))
}
let parse = SplitWords().then(ParseOrder(limit: 5))
print(parse.process("rope 5") == .success(Order(item: "rope", quantity: 5)))
print(parse.process("rope 6") == .failure(.rejected("too many", code: 6)))
print(outcome("wire 3", through: parse.map { $0.item }))
