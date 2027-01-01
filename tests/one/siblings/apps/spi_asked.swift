@_spi(Tools) import Lib
extension Person { func other() -> String { "own other" } }
func run() { let p = Person(id: 1, name: "a"); print(Person.dynamic(2), p.badge, p.label(), p.other(), toolName(), Gauge(3).n) }
