let update: (Int) -> Int = { n in
    total = (total ?? 0) + n
    history = [total!]
    return history[0]
}
var total: Int?
var history: [Int]!

print(update(4))
print(update(7))
