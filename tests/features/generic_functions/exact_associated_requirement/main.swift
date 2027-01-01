protocol Feed {
    associatedtype Issue: Error
}
struct Open: Feed { typealias Issue = Error }
func check<T: Feed>(_ candidate: () -> T) -> String { "any" }
func check<T: Feed>(_ candidate: () -> T) -> String where T.Issue == Never { "never" }
print(check { Open() })
