import Combine

final class Page { var lines: [String] = [] }

let page = Page()
let numbers = PassthroughSubject<Int, Never>()
let names = CurrentValueSubject<String, Never>("a")
var bag: [AnyCancellable] = []
bag.append(numbers.only { $0 > 1 }.write(to: page) { target, value in target.lines.append("only \(value)") })
numbers.send(1)
numbers.send(2)
bag.removeAll()
bag.append(numbers.erased().doubled().write(to: page) { target, value in target.lines.append("both \(value.0) \(value.1)") })
numbers.send(3)
bag.removeAll()
bag.append(numbers.beside(names).write(to: page) { target, value in target.lines.append("beside \(value.0) \(value.1)") })
numbers.send(4)
names.send("b")
print(page.lines)
