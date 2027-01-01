struct SampleErr: Error {}
func fail() throws { throw SampleErr() }
guard let greeting = Optional("hello") else { fatalError() }
let echo = { (s: String) in s }(greeting)
do {
    try fail()
} catch {
    if false {
        throw error
    }
    print(echo)
}
