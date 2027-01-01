import Foundation

func alone() {
    var slots = Slots(), maybe = Maybe()
    print("alone", slots.answers(), maybe.answers())
}
alone()

func shared() {
    var slots = Slots(), maybe = Maybe()
    let others: [AnyObject] = [slots.counted, slots.native, slots.root, maybe.counted!, maybe.list!, maybe.native!]
    withExtendedLifetime(others) { print("shared", slots.answers(), maybe.answers()) }
}
shared()

func copies() {
    var one = Copied()
    one.change { $0.number += 1 }
    one.change { $0.number += 1 }
    var two = one
    two.change { $0.number += 10 }
    two.change { $0.number += 10 }
    print(one.object.number, one.copies, two.object.number, two.copies)
}
copies()
