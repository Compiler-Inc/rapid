func ids(_ tokens: [Token]) -> [Int] {
    var all: [Int] = []
    for token in tokens { all.append(token.id) }
    return all
}

print(ids(tokens([1, 2])), token().id, ids(positive([-1, 6])))
do {
    print(ids(try limited([1, 2])))
    print(ids(try limited([1, 3])))
} catch {
    print("failed:", error)
}
for record in records([3]) + made([4], by: Record.self) + made([5], by: Special.self) { print(record.name) }
for holder in holders([6]) { print(holder.value) }
print(modes(["fast", "none", "slow"]))
for one in scaled([1, 2], Tenfold.self) { print(one.value) }
print(optionals([7]), numbers(["8", "x"]), texts([9, 10]), described([11]), parts("a,b"))
print(lists([12]), unchanged([13]), sizes(["four"]))
let table = Table(ids: ["a": 1, "b": 2])
print(table.ids(["a", "c"]), table.own(["b"]), found(["b", "a"], in: table))
