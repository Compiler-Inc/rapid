struct Outer: Codable {
    struct Synchronization: Codable {
        var enabled: Bool?
    }
    var synchronization: Synchronization?
}

let value = Outer(synchronization: Outer.Synchronization(enabled: true))
print(value.synchronization?.enabled ?? false)
