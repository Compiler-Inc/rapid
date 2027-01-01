@available(macOS, introduced: 10.0, obsoleted: 12.0)
func oldFn() -> Int { 1 }

func useOld() -> Int {
    oldFn()
}
