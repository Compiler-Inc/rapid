import Tools
struct Tools {}
struct Options: Decodable {
    @Stored(key: 1) var enabled = false
}
print(Options().enabled)
