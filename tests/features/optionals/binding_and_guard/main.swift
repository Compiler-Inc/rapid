for text in ["one", "two", "minus nine", "ten"] {
    print(describe(text))
}
print(both("one", "two"), both("two", "minus nine"), both("one", "one"), both("ten", "one"))
print(countShort(["ann", "", "christopher", "bruno"]))
print(drain(11), drain(nil))
let missing: Double? = half(-1)
print(missing == nil, half(7) == 3.5, shortName("abcdef") == nil)
