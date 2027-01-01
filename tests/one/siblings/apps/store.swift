func run() { let s = Store(); s.put(Row(id: 1, name: "z")); print(s.rows.count, s[0].name, Store.shared.rows.isEmpty) }
