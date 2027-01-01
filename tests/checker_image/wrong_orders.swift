import Foundation
struct Person { var name = "", age = 1 }
let people = [Person()]
_ = people.sorted(using: KeyPathComparator(\.nothing))
_ = people.sorted(using: KeyPathComparator(\String.count))
_ = [1].sorted(using: SortDescriptor(\.age))
_ = KeyPathComparator(\.age)
