let judges = [Lenient(), Strict()]
for judge in judges { ask(judge) }
for judge in judges { print(judge.seen.joined(separator: ", ")) }
