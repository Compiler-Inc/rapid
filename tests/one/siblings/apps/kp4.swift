struct Mine { var id: Int; var name: String }
struct Pair { let path: KeyPath<Mine, String> }
func run() {
    let k = \Mine.name, both = (\Mine.id, 1)
    let p = Pair(path: \.name)
    print(Mine(id: 1, name: "kp")[keyPath: k], [Mine(id: 1, name: "m")].map(\.name), Mine(id: 5, name: "")[keyPath: both.0], Mine(id: 1, name: "p")[keyPath: p.path])
}
