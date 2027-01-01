struct File {
    var name: String
    var permissions: Permissions = .editor

    mutating func lock() -> Bool {
        let removed = permissions.remove(.write)
        permissions.insert(.share)
        return removed != nil
    }
}

func common(_ a: File, _ b: File) -> Permissions {
    return a.permissions.intersection(b.permissions)
}

func missing(_ file: File) -> Permissions {
    return Permissions.all.subtracting(file.permissions)
}
