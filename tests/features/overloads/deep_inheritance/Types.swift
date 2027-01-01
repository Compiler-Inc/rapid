// More than eight steps up, and more than 64 protocols: nothing that a type inherits is lost.
struct T { let s = "outer" }
class C0 { struct T { let s = "inner" } }
class C1: C0 {}
class C2: C1 {}
class C3: C2 {}
class C4: C3 {}
class C5: C4 {}
class C6: C5 {}
class C7: C6 {}
class C8: C7 {}
class C9: C8 {}
class C10: C9 {}
class C11: C10 {}
class C12: C11 {}
final class D: C12 { func f() -> String { T().s } }
protocol P0 {}
protocol P1 {}
protocol P2 {}
protocol P3 {}
protocol P4 {}
protocol P5 {}
protocol P6 {}
protocol P7 {}
protocol P8 {}
protocol P9 {}
protocol P10 {}
protocol P11 {}
protocol P12 {}
protocol P13 {}
protocol P14 {}
protocol P15 {}
protocol P16 {}
protocol P17 {}
protocol P18 {}
protocol P19 {}
protocol P20 {}
protocol P21 {}
protocol P22 {}
protocol P23 {}
protocol P24 {}
protocol P25 {}
protocol P26 {}
protocol P27 {}
protocol P28 {}
protocol P29 {}
protocol P30 {}
protocol P31 {}
protocol P32 {}
protocol P33 {}
protocol P34 {}
protocol P35 {}
protocol P36 {}
protocol P37 {}
protocol P38 {}
protocol P39 {}
protocol P40 {}
protocol P41 {}
protocol P42 {}
protocol P43 {}
protocol P44 {}
protocol P45 {}
protocol P46 {}
protocol P47 {}
protocol P48 {}
protocol P49 {}
protocol P50 {}
protocol P51 {}
protocol P52 {}
protocol P53 {}
protocol P54 {}
protocol P55 {}
protocol P56 {}
protocol P57 {}
protocol P58 {}
protocol P59 {}
protocol P60 {}
protocol P61 {}
protocol P62 {}
protocol P63 {}
protocol P64 {}
protocol P65 {}
protocol P66 {}
protocol P67 {}
protocol P68 {}
protocol P69 {}
struct Many: P0, P1, P2, P3, P4, P5, P6, P7, P8, P9, P10, P11, P12, P13, P14, P15, P16, P17, P18, P19, P20, P21, P22, P23, P24, P25, P26, P27, P28, P29, P30, P31, P32, P33, P34, P35, P36, P37, P38, P39, P40, P41, P42, P43, P44, P45, P46, P47, P48, P49, P50, P51, P52, P53, P54, P55, P56, P57, P58, P59, P60, P61, P62, P63, P64, P65, P66, P67, P68, P69 {}
struct Later: P0 {}
extension Later: P1, P2, P3, P4, P5, P6, P7, P8, P9, P10, P11, P12, P13, P14, P15, P16, P17, P18, P19, P20, P21, P22, P23, P24, P25, P26, P27, P28, P29, P30, P31, P32, P33, P34, P35, P36, P37, P38, P39, P40, P41, P42, P43, P44, P45, P46, P47, P48, P49, P50, P51, P52, P53, P54, P55, P56, P57, P58, P59, P60, P61, P62, P63, P64, P65, P66, P67, P68, P69 {}
typealias Q0 = P1
typealias Q1 = Q0
typealias Q2 = Q1
typealias Q3 = Q2
typealias Q4 = Q3
typealias Q5 = Q4
typealias Q6 = Q5
typealias Q7 = Q6
typealias Q8 = Q7
typealias Q9 = Q8
typealias Q10 = Q9
typealias Q11 = Q10
typealias Q12 = Q11
struct Named: Q12 {}
protocol R0 { associatedtype Item; typealias Pair = (Item, Item) }
protocol R1: R0 {}
protocol R2: R1 {}
protocol R3: R2 {}
protocol R4: R3 {}
protocol R5: R4 {}
protocol R6: R5 {}
protocol R7: R6 {}
protocol R8: R7 {}
protocol R9: R8 {}
protocol R10: R9 {}
protocol R11: R10 {}
protocol R12: R11 {}
struct Holder: R12 { typealias Item = Int; func twice(_ x: Int) -> Pair { (x, x) } }
func first<A: P0>(_ x: A) -> String { "P0" }
func first<A>(_ x: A) -> String { "any" }
func last<A: P69>(_ x: A) -> String { "P69" }
func last<A>(_ x: A) -> String { "any" }
func second<A: P1>(_ x: A) -> String { "P1" }
func second<A>(_ x: A) -> String { "any" }

func run() {
    print(D().f())
    print(first(Many()), last(Many()), first(Later()), last(Later()))
    print(second(Named()), first(Named()))
    print(Holder().twice(3))
}
