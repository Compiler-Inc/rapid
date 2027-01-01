let states: [Loading<String>] = [
    .idle, .running(percent: 64), .done("four pages of text", attempts: -3), .failed("offline"),
]
for state in states {
    print(statusText(state), "/", state.value ?? "no value", "/", measured(state).value ?? -1)
}
let flag = Loading<Bool>.done(false, attempts: 2)
print(flag.value ?? true, flag.mapped { $0 ? 1.5 : -1.5 }.value ?? 0)
var tree = Tree<Int>.leaf
for value in [40, -2, 77, 15, 41] {
    tree = insert(value, into: tree)
}
print(tree.values, Tree<String>.node(.leaf, "root", .leaf).values)
