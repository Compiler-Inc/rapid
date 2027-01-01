protocol Marked {}

func requireMark<T: Marked>(_ value: T) {}

func visit<each T, each U>(_ values: repeat each T, others: repeat each U)
    where repeat each T: Marked {
    repeat requireMark(each values)
    repeat requireMark(each others)
}
