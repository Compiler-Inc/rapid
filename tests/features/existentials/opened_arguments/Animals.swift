protocol Animal { var name: String { get set } }

struct Cat: Animal { var name = "cat" }
final class Dog: Animal { var name = "dog" }

struct Pen<Resident> { var resident: Resident }

struct Keeper {
    func holds<A>(_ animal: A) -> String { return "\(A.self)" }
    static func feeds<A: Animal>(_ animal: A) -> String { return "\(A.self) \(animal.name)" }
    subscript<A: Animal>(animal: A) -> String { return "[\(A.self)]" }
}

func what<A>(_ value: A) -> String { return "\(A.self)" }
func maybe<A: Animal>(_ value: A?) -> String { return "\(A.self)" }
func same<A>(_ value: A) -> A { return value }
func penned<A>(_ value: A) -> Pen<A> { return Pen(resident: value) }
func pair<A: Animal, B: Animal>(_ number: Int, _ first: A, _ second: B) -> String { return "\(number) \(A.self) \(B.self)" }
func rename<A: Animal>(_ value: inout A) -> String {
    value.name += "er"
    return "\(A.self)"
}
func kind<A>(_ type: A.Type) -> String { return "\(A.self)" }
