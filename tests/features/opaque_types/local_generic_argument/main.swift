protocol Size { var count: Int { get } }
protocol Subsize: Size {}
struct Block: Subsize { let count: Int }
func read(_ item: some Size) -> Int { item.count }
struct Box<T> {
    func work(_ input: some Subsize) -> Int {
        let value: some Size = input
        return read(value)
    }
}
print(Box<Int>().work(Block(count: 27)))
