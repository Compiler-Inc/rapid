@testable import Lib

func errors() {
    for text in ["-4", "x", "12"] {
        do {
            let money = try parse(text)
            print(money.cents, money == .zero)
        } catch Fault.negative(let n) {
            print("negative", n)
        } catch {
            print(error)
        }
    }
}
