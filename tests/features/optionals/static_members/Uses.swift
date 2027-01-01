func weights() -> [Int?] {
    let own: Weight? = .blank
    let made: Weight? = .make()
    let heavy: Weight? = .heavy
    let inner: Weight? = .empty
    let nothing: Weight? = .none
    let plain: Weight = .blank
    return [own?.grams, made?.grams, heavy?.grams, inner?.grams, nothing?.grams, plain.grams]
}

func number() -> Int? {
    let value: Int? = .missing
    return value
}
