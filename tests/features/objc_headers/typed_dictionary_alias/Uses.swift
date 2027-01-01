import Foundation

func run() {
    let name: DetailKey = .name
    let alias: DetailKey = .alias
    print(name.rawValue, alias.rawValue, pairCount([name: "first", alias: "last"]))
}
