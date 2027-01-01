// A generic class below another one, with a condition on the parameter that it hands on.
protocol Named { var name: String { get } }
protocol Mark {}
struct Cat: Named, Mark { var name: String { "cat" } }
class Shelf<T> { var items: [T]; init(_ items: [T]) { self.items = items }; func text() -> String { "\(items.count)" } }
class NamedShelf<T: Named>: Shelf<T> { override func text() -> String { items.map(\.name).joined(separator: ",") } }
class LongShelf<S: Sequence>: Shelf<S.Element> where S.Element: Named { func first() -> String { items[0].name } }
class Outer { typealias Mark = Int }
class Inner<T: Mark>: Outer { let value: T; init(_ value: T) { self.value = value } }   // the protocol, not the member
