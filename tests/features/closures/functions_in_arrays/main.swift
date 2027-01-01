print(run(steps { $0 - 1 }, from: 5))
print(named()["a"]!(), named()["b"]!(), named()["c"] == nil)
print(maybe(true)?(1) ?? 0, maybe(false)?(1) ?? 0)
