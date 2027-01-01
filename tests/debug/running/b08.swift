import Darwin
protocol Animal { var name: String { get } }
struct Dog: Animal { let name: String; var age = 3; var pad = [1.5]; var more = "m" }
func talk(_ a: any Animal, _ b: Any, _ c: some Animal, _ e: any Error) { let s = a.name; let x = b; sync(); print(s, x) }
struct Bad: Error { var code = 7 }
@main struct M { static func main() { talk(Dog(name: "Rex"), 5, Dog(name: "Al"), Bad()) } }
