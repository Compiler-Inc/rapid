let f: () -> Void = {}
let g: () -> Any = f
print(g())
print(callVoidAsAny {})
