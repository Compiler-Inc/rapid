func width(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int, _ span: Span) -> Int {
    return span.to - span.from + g
}

func call() -> Int {
    return width(1, 2, 3, 4, 5, 6, 7, Span(from: 100, to: 350))
}
