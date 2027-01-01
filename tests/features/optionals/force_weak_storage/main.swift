final class Box {
    let number: Int
    init(_ number: Int) { self.number = number }
    func reader() -> () -> Int { { [weak self] in self!.number } }
}

func replace(_ box: inout Box, with other: Box) { box = other }

let first = Box(7), second = Box(9)
weak var slot = first
print(first.reader()())
replace(&slot!, with: second)
print(slot === second)
