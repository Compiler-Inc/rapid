protocol Named {
    static var name: String { get }
}

enum Red: Named {
    static let name = "red"
}

func typeName<T>(_ type: T.Type) -> String {
    "\(T.self)"
}

func valueName<T>(_ value: T) -> String {
    "\(T.self)"
}

func staticName<T: Named>(_ type: T.Type) -> String {
    T.name
}

/// Language mode 5 opens no metatype.
func names(_ type: any Named.Type) -> String {
    #if swift(>=6)
    return typeName(type) + ", " + valueName(type) + ", " + staticName(type)
    #else
    return valueName(type) + ", " + type.name
    #endif
}
