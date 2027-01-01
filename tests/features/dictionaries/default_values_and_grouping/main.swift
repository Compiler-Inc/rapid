print(mostCommon("she sells sea shells", 3))
print(mostCommon("", 3))
for line in describe(byLength(["one", "two", "three", "four", "", "five", "eleven"])) {
    print(line)
}
let signs = bySign([5, -3, 0, 12, -44, 7])
for key in signs.keys.sorted() {
    print(key, signs[key] ?? [])
}
print(signs["none"] == nil, letterCounts("banana")["a", default: -1], letterCounts("banana")["z", default: -1])
