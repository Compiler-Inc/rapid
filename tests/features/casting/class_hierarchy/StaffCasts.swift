func rank(_ person: Person) -> String {
    switch person {
    case let director as Director:
        return "director \(director.name) \(director.region) \(director.reports.count)"
    case let manager as Manager where manager.reports.isEmpty:
        return "idle manager \(manager.name)"
    case let manager as Manager:
        return "manager \(manager.name) \(manager.reports.count)"
    case let employee as Employee:
        return "employee \(employee.name) \(employee.salary)"
    case is Visitor:
        return "visitor"
    default:
        return "person \(person.name)"
    }
}

func employees(in people: [Person]) -> [Employee]? {
    return people as? [Employee]
}

func payroll(_ people: [Person]) -> Double {
    var total = 0.0
    for case let employee as Employee in people {
        total += employee.salary
    }
    return total
}

func promoted(_ person: Person?) -> Manager? {
    return person as? Manager
}
