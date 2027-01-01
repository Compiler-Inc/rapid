func occurrences<T: Tank>(of drop: T.Drop, in tank: T) -> Int {
    var count = 0
    for candidate in tank.drops where candidate == drop {
        count += 1
    }
    return count
}

func room<T: Tank>(_ tank: T) -> Int {
    return tank.capacity - tank.drops.count
}

func sameContents<A: Tank, B: Tank>(_ a: A, _ b: B) -> Bool where A.Drop == B.Drop {
    if a.drops.count != b.drops.count {
        return false
    }
    var iterator = b.drops.makeIterator()
    for drop in a.drops {
        if iterator.next() != drop {
            return false
        }
    }
    return true
}

func firstLetter<T: Tank>(_ tank: T) -> String where T.Drop == String {
    guard let name = tank.drops.first else {
        return "-"
    }
    return String(name.prefix(1))
}
