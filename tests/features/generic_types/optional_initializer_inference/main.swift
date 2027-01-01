protocol Thing {}
struct Item: Thing {}
struct Change<T> {
    let now: T
    let old: T
    init(now: T, old: T) {
        self.now = now
        self.old = old
    }
}
func report(_ current: any Thing, _ prior: (any Thing)?) {
    let value = Change(now: current, old: prior)
    print(value.now != nil, value.old != nil)
}
report(Item(), nil)
report(Item(), Item())
