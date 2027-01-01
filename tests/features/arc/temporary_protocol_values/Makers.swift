func box(_ number: Int) -> any Box { Crate(tag: Tag(number)) }
func shared(_ number: Int) -> any Shared { Shelf(number) }
func failure(_ number: Int) -> any Error { Failure(tag: Tag(number)) }
func pair(_ number: Int) -> (any Box, Int) { (box(number), number) }

func show(_ what: String, _ value: Int) { print(what, value) }
func show(_ values: [Int], _ last: Int) { print(values, last) }
func show(_ type: Any.Type, _ last: Int) { print(type, last) }
func each(_ values: Int..., last: Int) { print(values, last) }
