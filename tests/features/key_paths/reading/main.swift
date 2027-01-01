let nora = Person(
    active: true, name: "nora", age: 52, home: Address(number: 9, city: "ulm"),
    work: Address(number: 300, city: "bern"), scores: [4, 40])
let otto = Person(active: false, name: "otto", age: -1, home: Address(number: -2, city: "graz"), scores: [])
print(read(\.age, from: [nora, otto]))
print(read(\.scores.count, from: [nora, otto]))
print(texts(of: nora), texts(of: otto))
print(workCity(of: nora), workCity(of: otto))
print(nora[keyPath: numberPath(first: true)], otto[keyPath: numberPath(first: false)])
print(nora[keyPath: \.scores[1]], otto[keyPath: \.active])
print(numberPath(first: true) == \Person.home.number)
