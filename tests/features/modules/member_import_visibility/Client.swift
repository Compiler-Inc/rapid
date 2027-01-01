import Reexport

func run() {
    print("hello".capitalized, Int(Date(timeIntervalSince1970: 5).timeIntervalSince1970))
    print("HELLO".lowercased(), fromOther("HELLO"))
}
