import Foundation

/* The type of the value is named by what the predicate is given to. */
func longer(than pages: Int) -> Predicate<Book> {
    #Predicate { $0.pages > pages }
}
func tagged(_ tag: String) -> Predicate<Book> {
    #Predicate { $0.tags.contains(tag) || $0.title == tag }
}
func isEmptyNote() -> Predicate<Book> {
    #Predicate { $0.note?.isEmpty ?? true }
}
func noted(_ word: String) -> Predicate<Book> {
    #Predicate { book in
        if let note = book.note { note == word } else { book.pages > 100 ? true : false }
    }
}
