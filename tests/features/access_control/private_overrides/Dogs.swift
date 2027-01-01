class Dog: Animal {
    private func secret() -> Int { 77 }
    func own() -> Int { secret() }
}

class Trout: Fish { fileprivate var hint: Int { 3 } }

func everyone() -> [Animal] { [Animal(), Fish(), Shark(), Whale(), Dog(), Trout()] }
