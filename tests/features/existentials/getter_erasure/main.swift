protocol Input {
    associatedtype Element
    var first: Element { get set }
    var last: Element { get set }
}

struct Ends<T>: Input {
    var first: T
    var last: T
}

var input: any Input = Ends(first: 4, last: 9)
print(input.first, input.last)
