import Models
struct Reader {
    func name<V: Equatable>(_ pair: Types.Entries<V>.Element) -> String { pair.key }
}
print(Reader().name(("blue", 1)))
