protocol Source {}
protocol Value { var number: Int { get } }
struct Item: Source, Value { let number: Int }

extension Source {
    func copy<T: Value>(_ item: T) -> some Value { item }
}

func pick<T: Value>(_ source: any Source, _ x: T) -> any Value {
    source.copy(x)
}
print(pick(Item(number: 1), Item(number: 8)).number)
