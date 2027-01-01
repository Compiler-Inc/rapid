let a = Link()
do {
    let b = Link()
    a.next = b
    print(a.steps, a.next === b)
    withExtendedLifetime(b) {
        a.next = nil
        print(a.steps, a.next == nil)
        a.next = b
    }
}
print(a.steps, a.next == nil)

var tally = Tally()
tally.value = 3
tally.value += 2
print(tally.value, tally.writes)
