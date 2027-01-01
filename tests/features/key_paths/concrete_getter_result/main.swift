protocol Render {
    var value: Word { get }
}
struct Word: Render {
    var number: Int
    var value: Word { self }
}

func total(_ input: some Sequence<some Render>) -> Int {
    input.reduce(0) { $0 + $1.value.number }
}
func total(_ input: some Sequence<any Render>) -> Int {
    total(input.lazy.map(\.value))
}

let items: [any Render] = [Word(number: 4), Word(number: 9)]
print(total(items))
