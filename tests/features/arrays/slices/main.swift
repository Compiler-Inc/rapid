let values = [12, 45, -7, 88, 23, 9]
print(Array(middle(values)), bounds(values))
let (left, right) = halves(values)
print(Array(left), Array(right), right.startIndex, sum(left), sum(right))
print(largest(values[...]), largest(values[4...]), largest(values[2...2]))
print(replaced(values), values)
print(Array(values.dropLast(4)), Array(values.prefix(100)).count, values[3..<3].isEmpty)
