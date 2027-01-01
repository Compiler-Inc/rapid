extension One {
    init(plain n: Int) { a = Part(n); b = Part(n + 1) }
    init(early n: Int) throws { a = Part(n); try check(n); b = Part(n + 1) }
    init(after n: Int) throws { a = Part(n); b = Part(n + 1); try check(n) }
    init(twice n: Int) { a = Part(n); a = Part(n + 5); b = Part(n + 1) }
    init(over n: Int) { a = Part(n); b = Part(n + 1); if n > 10 { self = One(plain: n + 50); return }; b = Part(n + 7) }
}
extension Big {
    init(plain n: Int) { a = One(plain: n); c = Part(n + 9) }
    init(early n: Int) throws { a = One(plain: n); try check(n); c = Part(n + 9) }
}
