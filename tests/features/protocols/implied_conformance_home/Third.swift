extension Basic: Sized {}

func all() -> [any Named] {
    [Early(), Direct(), Later(), Basic(), Around(), Reversed(), Future(), Pair(first: 1), Base(), Leaf()]
}
