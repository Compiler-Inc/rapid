@available(macOS 99.0, *)
func futureOnly() -> Int { 1 }

func useFuture() -> Int {
    futureOnly()
}
