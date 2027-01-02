// Regression: passing a local optional class variable to a weak-storing init must
// keep the strong reference alive until the variable is overwritten with nil.
final class Item {
    var value: Int = 7
    init() {}
}
final class WeakBox {
    weak var target: Item?
    init(_ t: Item?) { self.target = t }
}
func run() {
    var item: Item? = Item()
    let box = WeakBox(item)
    print("before=\(box.target?.value ?? -1)")
    item = nil
    print("after=\(box.target?.value ?? -1)")
}
run()
