var words = Pair("north", "south", reversed: false)
print(words.values.0, words.values.1, words.updates)
words.values = ("east", "west")
print(words.values.0, words.values.1, words.updates)

func exercise() {
    var pair = Pair(Token(1), Token(2), reversed: true)
    weak var first = pair.values.0
    weak var second = pair.values.1
    print(pair.values.0.id, pair.values.1.id, pair.updates)
    pair.values = (Token(3), pair.values.0)
    print(first === pair.values.1, second == nil, pair.updates)
}
exercise()
