1:17 R <Self>
2:17 R <Self where Self : P>
3:17 R <Self>
4:17 R <Self where Self == Self.[Loop]Next.[Loop]Next, Self.[Loop]Next : Loop>
5:17 R <Self where Self == Self.[Tri]N.[Tri]N.[Tri]N, Self.[Tri]N : Tri>
8:14 <τ_0_0>
8:42 <τ_0_0>
8:66 <τ_0_0>
10:15 <τ_0_0>
12:48 <τ_0_0 where τ_0_0 : Q>
12:74 <τ_0_0 where τ_0_0 : Q>
14:13 <τ_0_0, τ_0_1 where τ_0_0 : Loop, τ_0_1 == τ_0_0.[Loop]Next>
15:13 <τ_0_0, τ_0_1 where τ_0_0 : Loop, τ_0_1 == τ_0_0.[Loop]Next>
16:13 <τ_0_0, τ_0_1, τ_0_2 where τ_0_0 : Loop, τ_0_0 == τ_0_2, τ_0_1 == τ_0_0.[Loop]Next>
17:13 <τ_0_0, τ_0_1 where τ_0_0 : Tri, τ_0_1 == τ_0_0.[Tri]N>
18:13 <τ_0_0, τ_0_1 where τ_0_0 : Tri, τ_0_1 == τ_0_0.[Tri]N.[Tri]N>
19:13 <τ_0_0 where τ_0_0 : Tri, τ_0_0 == τ_0_0.[Tri]N>
20:13 <τ_0_0, τ_0_1 where τ_0_0 : Tri, τ_0_1 : Tri, τ_0_0.[Tri]N.[Tri]V == τ_0_1.[Tri]N.[Tri]N.[Tri]V>
21:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Equatable, τ_0_0.[Q]A == Array<τ_0_1>>
22:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : P, τ_0_0.[Q]A == Box<τ_0_1>>
23:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Q, τ_0_0.[Q]A == Box<τ_0_1>>
24:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Q, τ_0_0.[Q]A == Box<τ_0_1>, τ_0_1.[Q]A == Int>
25:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : P, τ_0_0.[Q]A == Box<Box<τ_0_1>>>
26:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Q, τ_0_0.[Q]A == Box<τ_0_1.[Q]A>, τ_0_0.[Q]B == Box<τ_0_1.[Q]A>, τ_0_1.[Q]B == Box<τ_0_1.[Q]A>>
27:13 <τ_0_0 where τ_0_0 : Q, τ_0_0.[Q]A : Q, τ_0_0.[Q]A == τ_0_0.[Q]A.[Q]A>
28:13 <τ_0_0 where τ_0_0 : Q, τ_0_0.[Q]A == Box<τ_0_0.[Q]B>, τ_0_0.[Q]B : P>
29:13 <τ_0_0 where τ_0_0 : CQ>
30:13 <τ_0_0, τ_0_1 where τ_0_0 : CQ, τ_0_1 : Q, τ_0_1.[Q]A == Int>
31:13 <τ_0_0, τ_0_1 where τ_0_0 : GQ<τ_0_1>, τ_0_1 : P>
32:13 <τ_0_0, τ_0_1 where τ_0_0 : GQ<τ_0_1>, τ_0_1 : P2>
33:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 == Int, τ_0_0.[Q]A : GQ<Int>>
34:13 <τ_0_0 where τ_0_0 : Q, τ_0_0.[Q]A : SubGQ>
35:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Q, τ_0_0.[Q]A : C, τ_0_0.[Q]A == τ_0_1.[Q]A>
36:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Q, τ_0_0.[Q]A : SubGQ, τ_0_0.[Q]A == τ_0_1.[Q]A>
37:13 <τ_0_0 where τ_0_0 : StringProtocol, τ_0_0.[Collection]SubSequence == Substring>
38:13 <τ_0_0 where τ_0_0 : StringProtocol>
39:13 <τ_0_0 where τ_0_0 : BinaryInteger, τ_0_0 == τ_0_0.[Numeric]Magnitude>
40:13 <τ_0_0 where τ_0_0 : FixedWidthInteger>
41:13 <τ_0_0 where τ_0_0 : FixedWidthInteger, τ_0_0 : SignedInteger, τ_0_0.[Strideable]Stride == Int>
42:13 <τ_0_0 where τ_0_0 : BinaryFloatingPoint, τ_0_0.[BinaryFloatingPoint]RawSignificand : FixedWidthInteger>
43:13 <τ_0_0 where τ_0_0 : BinaryFloatingPoint, τ_0_0 == τ_0_0.[Strideable]Stride>
44:13 <τ_0_0 where τ_0_0 : RandomAccessCollection, τ_0_0.[Collection]Indices == Range<Int>>
45:13 <τ_0_0 where τ_0_0 : RandomAccessCollection, τ_0_0.[Collection]Index : Strideable, τ_0_0.[Collection]Index.[Strideable]Stride == Int>
46:13 <τ_0_0 where τ_0_0 : RandomAccessCollection, τ_0_0.[Collection]Index : Strideable, τ_0_0.[Collection]Indices == Range<τ_0_0.[Collection]Index>, τ_0_0.[Collection]Index.[Strideable]Stride : SignedInteger>
47:13 <τ_0_0 where τ_0_0 : Collection, τ_0_0.[Sequence]Element : Collection, τ_0_0.[Collection]Index == τ_0_0.[Sequence]Element.[Sequence]Element.[Sequence]Element, τ_0_0.[Sequence]Element.[Sequence]Element : Collection>
48:13 <τ_0_0, τ_0_1 where τ_0_0 : Collection, τ_0_1 : Collection, τ_0_1 == τ_0_0.[Sequence]Element, τ_0_0.[Collection]Index == τ_0_1.[Sequence]Element>
49:13 <τ_0_0 where τ_0_0 : Collection, τ_0_0.[Collection]Indices.[Collection]Indices.[Collection]Indices : RandomAccessCollection>
50:13 <τ_0_0 where τ_0_0 : Collection, τ_0_0.[Collection]Index : Hashable>
51:13 <τ_0_0 where τ_0_0 : Collection, τ_0_0.[Sequence]Element == String, τ_0_0.[Collection]SubSequence : Hashable>
52:13 <τ_0_0 where τ_0_0 : Collection, τ_0_0 == τ_0_0.[Sequence]Element>
53:13 <τ_0_0, τ_0_1 where τ_0_0 : Sequence, τ_0_1 : Collection, τ_0_0.[Sequence]Iterator == τ_0_1.[Sequence]Iterator>
54:13 <τ_0_0 where τ_0_0 : OptionSet, τ_0_0.[RawRepresentable]RawValue : FixedWidthInteger>
55:13 <τ_0_0 where τ_0_0 : Clock>
56:13 <τ_0_0, τ_0_1, τ_0_2 where τ_0_0 : Hashable, τ_0_2 : Collection, τ_0_2.[Sequence]Element == (key: τ_0_0, value: τ_0_1)>
57:13 <τ_0_0, τ_0_1, τ_0_2, τ_0_3 where τ_0_0 : Q, τ_0_1 : Q, τ_0_2 : Q, τ_0_3 : Q, τ_0_0.[Q]A == τ_0_1.[Q]A, τ_0_1.[Q]A == τ_0_2.[Q]A, τ_0_2.[Q]A == τ_0_3.[Q]A>
58:13 <τ_0_0, τ_0_1, τ_0_2, τ_0_3 where τ_0_0 : Q, τ_0_1 : Q, τ_0_2 : Q, τ_0_3 : Q, τ_0_0.[Q]A == τ_0_1.[Q]A, τ_0_1.[Q]A == τ_0_2.[Q]B, τ_0_2.[Q]A == τ_0_3.[Q]A, τ_0_2.[Q]B == τ_0_3.[Q]B>
59:13 <τ_0_0, τ_0_1, τ_0_2, τ_0_3 where τ_0_0 : Q, τ_0_1 == τ_0_2, τ_0_2 == τ_0_3, τ_0_3 == τ_0_0.[Q]A, τ_0_0.[Q]A == τ_0_0.[Q]B>
60:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Q, τ_0_0.[Q]A == (τ_0_0.[Q]B) -> τ_0_1.[Q]B, τ_0_0.[Q]B : P2, τ_0_0.[Q]B == τ_0_1.[Q]A>
61:13 <τ_0_0, τ_0_1, τ_0_2, τ_0_3, τ_0_4, τ_0_5 where τ_0_0 : Q, τ_0_1 : Q, τ_0_2 : Q, τ_0_3 : Q, τ_0_4 : Q, τ_0_5 : Q, τ_0_0.[Q]A : P, τ_0_0.[Q]A == τ_0_1.[Q]A, τ_0_0.[Q]B : Hashable, τ_0_0.[Q]B == τ_0_5.[Q]B, τ_0_2.[Q]A : P2, τ_0_2.[Q]A == τ_0_3.[Q]A, τ_0_4.[Q]A == τ_0_5.[Q]A>
62:17 R <Self where Self.[R1]X : Collection, Self.[R1]Y : Hashable, Self.[R1]Y == Self.[R1]X.[Sequence]Element>
63:17 R <Self where Self : R1, Self.[R1]X : RandomAccessCollection, Self.[R1]X == Self.[R2]Z.[R1]X, Self.[R2]Z : R1, Self.[R1]X.[Collection]Index == Int>
64:17 R <Self where Self : R2, Self.[R1]Y == String, Self.[R2]Z : R3>
65:13 <τ_0_0 where τ_0_0 : R2, τ_0_0.[R1]Y : P>
66:13 <τ_0_0 where τ_0_0 : R3, τ_0_0.[R1]X : MutableCollection>
67:13 <τ_0_0, τ_0_1 where τ_0_0 : R3, τ_0_1 : R1, τ_0_0.[R1]X == τ_0_1.[R1]X>
68:13 <τ_0_0 where τ_0_0 : R1, τ_0_0.[R1]X == τ_0_0.[R1]X.[Collection]SubSequence, τ_0_0.[R1]X.[Collection]Index : Strideable>
