// The counter advances without changing the pending work on one edge.
// The other edge updates both values and must return to the test.
@inline(never)
func ascending(_ end: Int, _ seed: Int) -> Int {
    var position = 0
    var pending = seed
    var total = 0
    while true {
        if pending == 0 {
            if position >= end { return total }
            position &+= 1
            if position & 7 != 0 { continue }
            pending = position
        } else {
            total &+= pending
            pending = 0
        }
    }
}

@inline(never)
func descending(_ start: Int, _ seed: Int) -> Int {
    var position = start
    var pending = seed
    var total = 0
    while true {
        if pending != 0 {
            total &+= pending
            pending = 0
        } else {
            if position <= 0 { return total }
            position &-= 1
            if position & 3 == 0 { pending = position }
        }
    }
}

var probes = 0
@inline(never)
func idle(_ value: Int) -> Bool {
    probes += 1
    return value == 0
}

@inline(never)
func observed(_ end: Int) -> Int {
    var position = 0
    var pending = 0
    var total = 0
    while true {
        if idle(pending) {
            if position >= end { return total }
            position &+= 1
            if position & 1 == 0 { continue }
            pending = position
        } else {
            total &+= pending
            pending = 0
        }
    }
}

precondition(ascending(0, 3) == 3)
precondition(ascending(70, 4) == 292)
precondition(ascending(8, Int.max) == Int.min + 7)
precondition(descending(0, -1) == -1)
precondition(descending(17, 2) == 42)
precondition(observed(6) == 9 && probes == 10)
