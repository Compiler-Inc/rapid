@inline(never)
func lookup(_ i: Int) -> (Int, UInt) {
    ([2, 3, 5, 7, 11][i], [2, 3, 5, 7, 11][i])
}
print(lookup(3))
