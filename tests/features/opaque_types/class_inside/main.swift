print(shared(), Kennel().dog.bark())
print(type(of: anyObject()), type(of: Kennel().dog), House().dog.bark(), House().number, type(of: House().owner))
let house = House()
print(house.pair.0.bark(), house.pair.1, list().map { $0.bark() })
var object: _? = anyObject()
weak var seen = object
print(seen === object)
object = nil
print(seen == nil)
