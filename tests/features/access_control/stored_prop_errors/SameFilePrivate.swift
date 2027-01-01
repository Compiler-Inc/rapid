struct Local {
    private var x: Int = 1
}

func readLocal() -> Int {
    Local().x
}
