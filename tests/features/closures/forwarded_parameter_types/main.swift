typealias Callback = (Int, [String]) throws -> Void
typealias Perform = (Int, Callback?) throws -> Void
func run(_ work: Perform, _ text: inout String) throws {
    try withoutActuallyEscaping({ count, path in
        text += path.joined(separator: ".")
        text += String(count)
    }, do: { action in try work(4, action) })
}
var s = ""
try run({ n, f in try f?(n, ["a", "b"]) }, &s)
print(s)
