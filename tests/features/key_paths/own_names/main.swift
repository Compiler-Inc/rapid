print(unit(KeyPath<Meters, Feet>()), unit(KeyPath<Feet, Meters>()))
print(unit(KeyPath<Meters, Feet>().appending(path: "a").appending(path: "b")))
print(lengths([Route(), Route(length: 5)]))
