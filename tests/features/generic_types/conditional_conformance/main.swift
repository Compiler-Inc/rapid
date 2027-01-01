let stamps = [Stamp(country: "north", value: 1.5), Stamp(country: "south", value: 20)]
print(run(sheet(stamps), copies: 2))
print(run(Wrapper(mark: 1, item: Wrapper(mark: 2, item: -30)), copies: 1))
print(erased(sheet(stamps)))
print(erased(Wrapper(mark: 5, item: "plain")))
print(erased([4, 5, 6]), erased(2.5))
print(Wrapper(mark: 5, item: "a") == Wrapper(mark: 5, item: "a"))
print(Wrapper(mark: 5, item: "a") == Wrapper(mark: 6, item: "a"))
print(Wrapper(mark: 5, item: [1, 2]) != Wrapper(mark: 5, item: [1, 3]))
