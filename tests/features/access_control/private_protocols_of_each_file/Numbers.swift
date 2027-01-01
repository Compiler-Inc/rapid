private protocol Named { var name: Int { get } }
extension Int: Named { fileprivate var name: Int { self * 3 } }

private func next<T: Named>(_ value: T) -> Int { value.name + 1 }

func number() -> Int { next(5) }
func isNumbered(_ value: Any) -> Bool { value is any Named }
