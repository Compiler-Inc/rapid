import Foundation

print(find("x", in: "axb"), find("X", in: "axb"), findAnyCase("X", in: "axb"))
print(raw(both()), raw([]), raw(made(9)), raw(.literal), swap("banana"))
var search = Search(word: "SUN")
print(search.runs("sunset"))
search.loosen()
print(search.runs("sunset"), search.options.rawValue, search.options.contains(.literal))
print(key(), missing() == NSNotFound, name().rawValue, domain(), empty().count)
