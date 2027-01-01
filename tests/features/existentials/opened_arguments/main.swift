let animals: [any Animal] = [Cat(), Dog()]

for animal in animals {
    print(what(animal), what(animal as any Animal), what((animal as any Animal)))
    print(maybe(animal), what(same(animal)), penned(animal).resident.name)
    print(Keeper().holds(animal), Keeper.feeds(animal), Keeper()[animal])
    print(what(type(of: animal)), what(animals[0]))
}
print(pair(1, animals[0], animals[1]), pair(2, animals[1], animals[0]))

func renamed() {
    var changed: any Animal = Cat(name: "old")
    print(rename(&changed), changed.name)
}
renamed()

let error: any Error = CancellationError()
print(what(error), what(error as any Error))

let types: [any Animal.Type] = [Cat.self, Dog.self]
for type in types { print(kind(type), what(type)) }

/* The value is taken out before everything else in the call is evaluated. */
func step<T>(_ title: String, _ value: T) -> T {
    print("step", title)
    return value
}
func keeper() -> Keeper { return step("keeper", Keeper()) }
func animal(_ title: String) -> any Animal { return step(title, Cat() as any Animal) }

print(pair(step("number", 3), animal("first"), animal("second")))
print(keeper().holds(animal("held")))
