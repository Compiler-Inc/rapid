class Thing { let name = "n"; class var tag: String { "t" }; required init() {}; func line() -> String { name } }
class Holder<A, B>: Thing { var a: A?; var b: B?; convenience init(_ a: A, _ b: B) { self.init(); self.a = a; self.b = b } }
protocol Priced { var price: Int { get } }
protocol Shown: Thing { var note: String { get } }
extension Shown { func both() -> String { note + line() } }
protocol Keeping { associatedtype Kept: Thing; var kept: Kept { get } }
final class Book: Thing, Priced { let price = 2 }
final class Label: Thing, Shown { let note = "l" }
final class Shelf: Holder<Int, String>, Priced { let price = 9 }
struct Box: Keeping { let kept = Book() }

func receipt<T: Thing & Priced>(_ x: T) -> (String, Int) { (x.line(), x.price) }
func cheapest<T>(_ xs: [T]) -> T? where T: Thing, T: Priced { xs.min { $0.price < $1.price } }
func plain<T: Thing>(_ x: T) -> Thing { x }
func make<T: Thing>(_ type: T.Type) -> (T, String) { (type.init(), T.tag + type.tag) }
func first<A, T: Holder<A, String> & Priced>(_ x: T) -> A? { x.a }
func inside<K: Keeping>(_ x: K) -> String { x.kept.line() }
func up(_ x: any Thing & Priced) -> Thing { x }
func fill<A, B>(_ x: Holder<A, B>, _ a: A, _ b: B) -> B { x.a = a; return b }

let one = receipt(Book())
let low = cheapest([Book()])
let any = plain(Book())
let made = make(Book.self)
let head = first(Shelf())
let deep = inside(Box())
let above: Thing = up(Book())
let both = Label().both()
let filled = fill(Holder([1], nil as Int?), [2, 3], 4)

typealias Entry = (id: Int8, info: (label: String, weight: Double), flag: Bool)
let weight = \Entry.1.1
let label = \Entry.info.label

protocol Named { associatedtype ID: Equatable; var id: ID { get } }
@propertyWrapper struct Kept<C> { var wrappedValue: C }
struct Word: Named { @Kept var id = [1, 2, 3] }
let kind = Word.ID.self

struct NarrowResult<A, B: Error> {
    init(holding value: A) {}
    init(running body: @escaping () -> Result<A, B>) {}
    func plain() -> A where B == Never { fatalError() }
}
let selectedClosure = NarrowResult { () -> Result<Bool, Error> in .success(true) }.plain()
