package enum E { case z, a, b }
package func pick(_ i: Int) -> E { i == 0 ? .a : .b }
