let reader = PositionReader()
let mapped = reader.position(at: "32")
print(mapped?.line ?? -1, mapped?.column ?? -1)
print(reader.position(at: "x") == nil)
