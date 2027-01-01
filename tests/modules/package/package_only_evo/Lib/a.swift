package struct Pk { package var a: Int; package init(a: Int) { self.a = a } }
package func f(_ p: Pk) -> Int { p.a + 1 }
