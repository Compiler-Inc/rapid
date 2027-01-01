struct Frame<T: Codable> {
    func emit(_ i: Int) { print(i) }
}
Frame<String>().emit(42)
