let animals: [any Animal] = [
    Fish(depth: 12.5, name: "carp"),
    Dog(age: 3, name: "pip"),
    Dog(age: 14, name: "old bess"),
    Hen(name: "greta", eggs: 21),
]
for line in rollCall(animals) {
    print(line)
}
print(legCount(animals))
print(Fish(depth: 1, name: "eel").sound(), Dog(age: 11, name: "rex").describe(1))
