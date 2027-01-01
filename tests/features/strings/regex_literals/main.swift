print(hasDigits("a1"), hasDigits("b"), joined("a  b c"))
let found = setting("key=value")!
print(found.0, found.1, setting("key") == nil)
print(pairs("abac"), items("a, b,c"))
print(rest(of: "xyz")!, rest(of: "yz") == nil, width("12px")!, width("7/")!)
print(kind(of: "abc"), kind(of: "42"), kind(of: "a1"))
