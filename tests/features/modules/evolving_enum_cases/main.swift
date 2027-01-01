import Choices

print(score(.absent), score(.first(8)), score(.empty), score(.pair(left: 9, right: 2)))
if case let .first(n) = selected() { print(n) }
print(read(.on, .some(count: 19), .b))
print(sum(.position(value: (x: 2, y: 3))))
