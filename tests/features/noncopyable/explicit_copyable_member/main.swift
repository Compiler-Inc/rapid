let h = Handle(Pair(42))
print(h.read { $0.count })
print(h[\.count])
