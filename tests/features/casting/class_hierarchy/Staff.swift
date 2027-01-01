class Person {
    var name: String
    init(name: String) { self.name = name }
}

class Employee: Person {
    var salary: Double
    init(name: String, salary: Double) {
        self.salary = salary
        super.init(name: name)
    }
}

class Manager: Employee {
    var reports: [Person] = []
}

final class Director: Manager {
    var region: Int8 = -3
}

class Visitor: Person {}
