import MacroAliasesC

#if hasFeature(ImportMacroAliases) && $ImportMacroAliases
func runAliases() -> [Int32] {
    let initial = COUNTER
    COUNTER = 7
    let scaled = SCALE(4)
    let stepped = STEP(5)
    let summed = ADD_PAIR(FACTOR, COUNTER)
    let doubled = TWICE(6)
    let mode: Int32 = DEFAULT_MODE
    let small: Int16 = ONE_SMALL
    return [initial, COUNTER, scaled, stepped, summed, doubled, mode, Int32(small)]
}
#else
#error("Expected ImportMacroAliases feature to be enabled")
#endif
