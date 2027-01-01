import Foundation

let counter = Counter()
counter.add(3)
counter.addWeakly(4)
print(counter.current())
counter.run(counter.item())
counter.run { counter.add(1) }
print(counter.waited())
print(grouped(["a", "bcd", ""]))
print(block("x")(1, "y"), closure(block("z"))(2, "w"))
print(compare()(1, 2), compare()(2, 2), compare()(3, 2))
maybe(true) { print("called") }?()
print(maybe(false) { print("not called") } == nil)
print(sorted([3, 1, 2]), texts(["a", "b", "c"]))
