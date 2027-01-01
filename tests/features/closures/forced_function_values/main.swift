let hooks = Hooks()
hooks.make = { 3 }
hooks.show = { print("shown", $0) }
hooks.show("n = \(hooks.make() + 1)")
hooks.make = nil
print(hooks.make == nil, factorial(5))
