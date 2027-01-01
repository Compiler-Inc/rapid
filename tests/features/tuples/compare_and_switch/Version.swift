struct Version {
    var major: Int
    var minor: Int
    var name: String

    var key: (Int, Int, String) {
        return (major, minor, name)
    }
}

func isOlder(_ left: Version, _ right: Version) -> Bool {
    return left.key < right.key
}

func isSame(_ left: Version, _ right: Version) -> Bool {
    return left.key == right.key
}
