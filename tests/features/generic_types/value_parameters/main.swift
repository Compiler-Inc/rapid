if #available(macOS 26, iOS 26, *) {
    let grid = Grid<2, 3>(cells: [1, 2, 3, 4, 5, 6])
    print(grid.text, grid.turned().text, Grid<2, 3>.size, Grid<4, 5>.rows, grid == Grid<2, 3>(cells: []))
    print(Grid<2, 2>(cells: [1, 2, 3, 4]).trace, Grid<1, 4>(cells: []).isLine)
    print(total(Fixed<3>(), Fixed<9>()), value(Fixed< -7>()), Fixed<3>() == Fixed<3>())
    print((Fixed<3>() as Any) is Fixed<3>, (Fixed<3>() as Any) is Fixed<4>, Fixed<12>.self)
    let pair: Buffer<2, String> = Pair()
    print(pair.add("a"), pair.add("b"), pair.add("c"), pair.items)
}
