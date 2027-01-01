protocol Animal { var name: String { get }; func speak(to other: String) -> String }
struct Dog: Animal { let name: String; func speak(to other: String) -> String { let words = name + " to " + other; return words } }
func talk(_ a: any Animal) { let s = a.speak(to: "me"); print(s) }
@main struct M { static func main() { talk(Dog(name: "Rex")) } }
