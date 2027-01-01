import Foundation

let item: Any = Book()
print((item as? Named)?.title() ?? "none")
print(class_conformsToProtocol(Book.self, Named.self))
