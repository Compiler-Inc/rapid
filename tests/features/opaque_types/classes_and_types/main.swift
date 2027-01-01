func age(_ animal: Animal) -> Int { animal.age }
func legs<N: Named>(_ named: N) -> String { "\(N.kind) \(named.legs)" }

let plain = animal()
plain.age = 5
print(plain.age, age(plain), animal().age, plain.older().age)
let horse = named()
print(horse.age, horse.legs, legs(horse), age(horse))
horse.age = 7
print(horse.legs, horse.older().age)
let thing = object()
print(thing === thing, thing === object(), (thing as? Horse)?.age ?? 0)
print(furniture(), furniture().kind)
print(legs(Stable().first), Stable().kinds.map { $0.kind })
