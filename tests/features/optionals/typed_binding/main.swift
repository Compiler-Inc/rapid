let store = Store()
print(guarded(store), missing(store), repeated(store))
print(chained([1: Profile(person: Person(name: "Ada"))]), chained([:]))
