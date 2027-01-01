func show(_ person: Person) -> String {
    if let age = person.age {
        return "\(person.name) is \(age)"
    }
    return "\(person.name) did not say"
}
