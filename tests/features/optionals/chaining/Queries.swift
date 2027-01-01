func topManagerName(_ person: Person?) -> String? {
    return person?.manager?.manager?.name
}

func lampPower(_ person: Person?) -> Double? {
    return person?.desk?.lamp?.watts
}

func firstItemLength(_ person: Person) -> Int? {
    return person.manager?.desk?.items.first?.count
}

func moveUp(_ person: Person) -> Bool {
    let moved: Void? = person.manager?.desk?.floor += 10
    return moved != nil
}

func managerGreeting(_ person: Person) -> String? {
    return person.manager?.greeting("hi")
}
