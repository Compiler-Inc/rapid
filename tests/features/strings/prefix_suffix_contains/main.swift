let paths = ["/home/notes.txt", "photo.old.png", "/etc/.hidden.txt", "README", "a/b/c.txt"].map { FilePath(text: $0) }
for path in paths {
    print(path.isAbsolute, path.name, path.fileExtension ?? "none", path.has("txt"))
}
print(sources(paths))
print(shortened("a fairly long sentence", 9), shortened("short", 9), shortened("", 3), separator: "|")
print(mentions("The Red Boat", "red b"), mentions("The Red Boat", "blue"))
print(withoutPrefix("unhappy", "un"), withoutPrefix("happy", "un"))
print("abc".contains(Character("b")), "abc".hasPrefix("abcd"), "abc" < "abd", "Z" < "a")
