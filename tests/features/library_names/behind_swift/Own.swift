// A protocol of the program may be called like one of a library. An actor conforms to that of the library.
protocol Actor {}
struct Player: Actor {}
actor Bank { func kind() -> String { describe(self) } }

func describe<T: Actor>(_ t: T) -> String { "plays" }
func describe<T>(_ t: T) -> String { "anything" }
