print(points([1, 2]), strings([6, 7]), text("a b".split(separator: " ")))
print(boxes(["a", "b"]).map(\.value), try! checked([1, 2]))
do { _ = try checked([1, -2]) } catch { print(error) }
print(makePoint(8), describe(makeItem("i")), Factory().node("n").name, Factory().point!(5))
print(items(["t"]).map(describe), pick(true)(1), pick(false)(1), applied())
