func run() { let k = \Row.name; print(Row(id: 1, name: "kp")[keyPath: k], [Row(id: 1, name: "m")].map(\.name)) }
