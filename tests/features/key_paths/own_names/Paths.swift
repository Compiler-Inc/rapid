/// Classes of the program with the names of the library's, and other rules: the second argument is the one handed up.
class PartialKeyPath<Tail> {
    var steps: [String] = []
}

class KeyPath<Head, Tail>: PartialKeyPath<Tail> {
    func appending(path: String) -> KeyPath<Head, Tail> {
        steps.append(path)
        return self
    }
}

struct Meters {}
struct Feet {}
