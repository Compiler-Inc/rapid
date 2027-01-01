import Foundation

func show(_ title: String) {
    print(title, journal.joined(separator: ", "))
    journal = []
}

func base() {
    let b = Base(second: "plain")
    b.friend = b
    b.count += 1
}
base()
show("base:")

func lowest(_ quiet: Bool) {
    let l = Lowest(quiet: quiet)
    let other: NSObject = l
    print(other === l, l.own?.name ?? "none")
}
lowest(false)
show("loud:")
lowest(true)
show("quiet:")

func numbers() -> Double { OnlyNumbers().sum }
print(numbers())

weak var gone: Middle?
autoreleasepool {
    let m = Middle(second: "pool")
    gone = m
    withExtendedLifetime(m) {
        m.own = nil
        show("own:")
    }
}
print(gone == nil)
show("middle:")

nonisolated(unsafe) let owner = Base(second: "owner")
func holder() {
    let h = Holder(owner: owner)
    h.action = { journal.append("action") }
}
holder()
show("holder:")
