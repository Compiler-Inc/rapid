struct ChainNote { var text: String; func m() -> Int { text.count } }
func badDoubleOptChain(_ x: borrowing ChainNote??) -> Int? { x??.m() }
