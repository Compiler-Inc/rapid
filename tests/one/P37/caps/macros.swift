import Foundation
func small() -> Predicate<Int> { return #Predicate<Int> { $0 < 10 } }
