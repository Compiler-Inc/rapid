protocol Layer { associatedtype Value }
protocol Source { associatedtype Encoding: Layer }
extension String: Source {
    struct Encoding: Layer { typealias Value = String }
}
struct Row<T: Source> where T.Encoding.Value == T {
    let item: T
}
let x = Row<String>(item: "done")
print(x.item)
