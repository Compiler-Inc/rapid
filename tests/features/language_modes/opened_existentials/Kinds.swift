protocol Animal {
    var legs: Int { get }
}

struct Dog: Animal {
    var legs = 4
}

final class Bird: Animal {
    let legs = 2
}

struct Broken: Error {
    let code: Int
}

func kind<T>(_ value: T) -> String {
    "\(T.self)"
}

func errorKind<E: Error>(_ value: E) -> String {
    "\(E.self)"
}

func animalKind<A: Animal>(_ value: A) -> String {
    "\(A.self) \(value.legs)"
}

func kindsOfAny(_ value: Any) -> String {
    kind(value)
}

func kindsOfAnimal(_ animal: any Animal) -> String {
    kind(animal) + ", " + animalKind(animal)
}

func kindsOfError(_ error: any Error) -> String {
    kind(error) + ", " + errorKind(error)
}

func kindsOfObject(_ object: AnyObject) -> String {
    kind(object)
}
