let pair = Pair(12)
let holder = View(field: pair.first)
holder.current += 5
print(pair.first.total, pair.second.total)
pair.second -= 4
print(pair.first.total)
print(make().total)
