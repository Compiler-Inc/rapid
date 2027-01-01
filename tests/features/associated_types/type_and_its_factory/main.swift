print(all())
func names<T: Typed>(_ values: [T]) -> [String] { values.map(describe) }
print(names([Mode(number: 4), Mode(number: 5)]), names([Page(number: 6)]))
let named: any Named = Factory<Page>.make(8)
print(named.name)
