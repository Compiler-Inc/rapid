import Foundation

/* A string literal is one element here and a collection of characters there. */
let atSea = #Predicate<Book> { $0.tags.contains("sea") && !$0.title.isEmpty }
let withT = #Predicate<Book> { $0.title.contains("t") }
let either = #Predicate<Book> { $0.title.contains("ps") || $0.note != nil }
let few = #Predicate<Book> { $0.tags.filter { $0 != "map" }.count < 1 }
