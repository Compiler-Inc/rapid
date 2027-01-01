print(await later(.milliseconds(1), Swift.Task { 5 }), await Task { 4 }.twice())
let counter = start()
print(counter.add(2), counter.add(3))
print(describe(Player()), describe(1), await Bank().kind())
