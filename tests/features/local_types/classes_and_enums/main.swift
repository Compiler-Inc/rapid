do {
    let all = animals()
    for animal in all { print(animal.say(), type(of: animal)) }
}
print(shapes())
print(levels())
print(sorted(["pear", "fig", "apple", "fig", "kiwi"]))
for n in [3, 12, 40, -1] {
    do { print(try failing(n)) } catch { print("error:", error) }
}
print(boxed())
