func source<T: Source>(_ type: T.Type) -> String {
    "\(T.Part.self)"
}

func whole<T: Whole>(_ type: T.Type) -> String {
    "\(T.Part.self)"
}
