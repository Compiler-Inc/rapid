let people = [
    Person(name: "margaret", nickname: "peg", age: 71),
    Person(name: "tom", age: 9),
    Person(name: "x", age: -1),
]
for person in people {
    let made = tag(for: person)
    print(made.text, made.size)
}
