final class Item {
    let n: Int
    init(_ n: Int) { self.n = n }
}
final class Holder {
    weak var current: Item?
    unowned var other: Item
    unowned(unsafe) var raw: Item
    init(_ item: Item) {
        current = item
        other = item
        raw = item
    }
}
enum Stop: Error { case done }
func replace(_ slot: inout Item?, _ value: Item) throws {
    slot = value
    throw Stop.done
}
func change(_ slot: inout Item, _ value: Item) {
    slot = value
}
func run() {
    let a = Item(4)
    let b = Item(7)
    let holder = Holder(a)
    withExtendedLifetime((a, b)) {
        do { try replace(&holder.current, b) } catch { print(holder.current!.n) }
        change(&holder.other, b)
        print(holder.other.n)
        change(&holder.raw, b)
        print(holder.raw.n)
        withUnsafeMutablePointer(to: &holder.current) {
            print($0.pointee!.n)
            $0.pointee = a
        }
        print(holder.current!.n)
    }
}
run()
