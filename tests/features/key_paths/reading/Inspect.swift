func read(_ path: KeyPath<Person, Int>, from people: [Person]) -> [Int] {
    var values: [Int] = []
    for person in people {
        values.append(person[keyPath: path])
    }
    return values
}

func texts(of person: Person) -> [String] {
    let paths: [KeyPath<Person, String>] = [\Person.name, \Person.home.city, \Person.initials]
    return paths.map { person[keyPath: $0] }
}

func workCity(of person: Person) -> String {
    let path = \Person.work?.city
    return person[keyPath: path] ?? "at home"
}

func numberPath(first: Bool) -> KeyPath<Person, Int16> {
    let house: KeyPath<Person, Address> = \.home
    let number: KeyPath<Address, Int16> = \.number
    if first {
        return house.appending(path: number)
    }
    return \Person.home.number
}
