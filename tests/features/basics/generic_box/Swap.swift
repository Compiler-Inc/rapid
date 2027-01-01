func swapped(_ pair: Pair<Int, String>) -> Pair<String, Int> {
    return Pair(first: pair.second, second: pair.first)
}
