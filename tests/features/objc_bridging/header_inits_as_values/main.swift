import Foundation

print(names(["a", "b"]).map(\.length), numbers([1, 2]).map(\.stringValue))
print(try! patterns(["(a)(b)", "c"]))
do { _ = try patterns(["("]) } catch { print((error as NSError).domain) }
print(predicates([true, false]), urls(["https://example.com/a", ""]))
