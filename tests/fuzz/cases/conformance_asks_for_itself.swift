// fuzz: error
protocol P {}
extension Array: P where Element: P {}
struct Box<T> {}
extension Box: P where T: P, Box<[T]>: P {}
extension Int: P {}
func use<T: P>(_ t: T) {}
func run() { use(Box<Int>()) }
