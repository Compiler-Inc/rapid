func rename(_ employee: inout Employee, to name: String) {
    employee.tags.append("was " + employee.name)
    employee.name = name
}

func move(_ staff: inout [Employee], from: Int16, to: Int16) -> Int {
    var moved = 0
    for index in 0..<staff.count {
        if staff[index].address.number == from {
            staff[index].address.number = to
            staff[index].address.street += " (new)"
            moved += 1
        }
    }
    return moved
}

func reorganize(_ staff: [Employee]) -> [Employee] {
    var copy = staff
    raiseAll(&copy, by: 50)
    rename(&copy[1], to: "Noor")
    copy[0].tags[0] = "lead"
    copy[2].active.toggle()
    return copy
}

func line(_ e: Employee) -> String {
    return "\(e.name) \(e.active) \(e.salary) \(e.address.street) \(e.address.number) \(e.tags)"
}
