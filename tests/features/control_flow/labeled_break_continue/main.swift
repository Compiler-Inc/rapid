let grid = Grid(cells: [[3, 4], [5, 6, 7], [8, -2, 9], [-1], [10]])
if let position = firstNegative(in: grid) {
    print(position.row, position.column)
}
print(firstNegative(in: Grid(cells: [[1], []])) == nil)
print(primes(below: 50))
print(sumOfCleanRows(grid))
print(sumOfCleanRows(Grid(cells: [[1, 2], [4, 99], [100]])))
print(run(["a", "skip", "b", "nothing", "c", "stop", "d"]))
print(run([]))
print(checked(3), checked(11), checked(14), separator: "|")
