print(one(.walk(3)), one(.walk(12)), one(.ride(line: "U1", stops: 1)), one(.ride(line: "U2", stops: 4)), one(.wait), one(nil))
print(two(.walk(3)), two(.ride(line: "U1", stops: 1)), two(.wait), two(nil), two(.some(nil)))
print(distance([.walk(2), nil, .walk(5), .ride(line: "a", stops: 3)]), distance([nil, .walk(5)]), distance([]))
print(ending(.found(1)), ending(Ending.none), ending(nil))
