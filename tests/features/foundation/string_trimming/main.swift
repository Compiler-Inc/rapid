import Foundation

let cleaner = Cleaner()
print("[" + cleaner.trimmed("  \n\t two words \r\n") + "]", "[" + cleaner.trimmed(" \n ") + "]")
print(cleaner.bare("?! wait, what... "), cleaner.bare("...").isEmpty)
print(cleaner.slug("  Big News: 42 Cats & 1 Dog! "), cleaner.punctuation.contains("!"), cleaner.punctuation.contains("a"))
let template = Template(source: "Hi {name}, {name} has {count} of 250 in room 12")
print(template.filled(name: "Ida", count: -9))
print(template.masked(), template.firstBrace() ?? -1)
print(Template(source: "plain").firstBrace() == nil, "a--b--c".components(separatedBy: "--"))
