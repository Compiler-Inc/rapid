func giveInt() -> Int { return lastInt(1, 2, 3, 4, 5, 6, 7, 8, 9) }
func giveSmall(_ on: Bool) -> Int { return lastSmall(1, 2, 3, 4, 5, 6, 7, 8, -9, on, -300) }
func giveText(_ s: String) -> String { return lastText(s, "b", "c", "d", s) }
func giveMixed() -> Double { return eightAndEight(1, 0.5, 2, 1.5, 3, 2.5, 4, 3.5, 5, 4.5, 6, 5.5) }
