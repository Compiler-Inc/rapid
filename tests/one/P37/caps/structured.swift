func one() async -> Int { return 1 }
func two() async -> Int {
    async let a = one()
    async let b = one()
    return await a + b
}
