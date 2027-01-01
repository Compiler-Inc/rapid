public final class Row {
    var value = 0
    @inline(never)
    func visit(_ body: (Int, Int?) -> Void) {
        for index in 0...value {
            body(index, index)
        }
    }
}

@inline(never)
public func update(_ source: Row, _ make: () -> Row) throws {
    let target = make()
    target.visit { index, other in
        if let other = other {
            target.value = source.value + index + other
        }
    }
}

let input = Row()
input.value = 13
let output = Row()
try! update(input) { output }
print(output.value)
