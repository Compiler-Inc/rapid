func invalidWeak(_ number: Int) -> () -> Int {
    { [weak number] in number ?? 0 }
}

func invalidUnowned(_ number: Int) -> () -> Int {
    { [unowned number] in number }
}
