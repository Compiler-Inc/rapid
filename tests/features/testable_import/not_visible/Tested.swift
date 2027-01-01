@testable import Lib

func fourth() -> Int { helper() + Box().inner() }
func fifth() -> Int {
    onlyHere()
}
func sixth() -> Int {
    Box().own()
}
func seventh() -> Int {
    Box().part
}
