protocol Runner {}
extension Runner {
    func run(_ input: Int32) -> Int32 {
        let callback: @convention(c) (Int32, Int32) -> Int32 = { value, offset in
            guard let answer = Optional(value).map({ $0 + offset }) else { return -1 }
            return answer
        }
        return callback(input, 7)
    }
}
struct Example: Runner {}
print(Example().run(9))
