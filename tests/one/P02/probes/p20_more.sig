1:17 R <Self>
2:17 R <Self>
5:14 <τ_0_0>
5:22 <τ_0_0>
6:17 R <Self where Self : C>
7:15 <τ_0_0>
9:17 R <Self>
11:17 R <Self>
12:17 R <Self>
13:13 <τ_0_0 where τ_0_0 : Bq, τ_0_0 : Zq, τ_0_0.[Zq]Aa == τ_0_0.[Bq]Zz>
14:13 <τ_0_0, τ_0_1 where τ_0_0 : Bq, τ_0_1 : Zq, τ_0_0.[Bq]Zz == τ_0_1.[Zq]Aa>
15:17 R <Self>
16:17 R <Self>
17:13 <τ_0_0 where τ_0_0 : R0, τ_0_0 : R1, τ_0_0.[R0]S : P>
18:13 <τ_0_0 where τ_0_0 : R0, τ_0_0 : R1, τ_0_0.[R0]S == τ_0_0.[R1]X>
19:13 <τ_0_0 where τ_0_0 : R0, τ_0_0 : R1, τ_0_0.[R0]S == τ_0_0.[R0]Y>
20:17 R <Self where Self : R1>
21:13 <τ_0_0 where τ_0_0 : R2, τ_0_0.[R1]S : P>
22:13 <τ_0_0 where τ_0_0 : R0, τ_0_0 : R2, τ_0_0.[R0]S : P>
23:13 <τ_0_0 where τ_0_0 : R2, τ_0_0.[R1]S == τ_0_0.[R2]W>
24:13 <τ_0_0 where τ_0_0 : R2, τ_0_0.[R2]W == τ_0_0.[R1]X>
26:17 R <Self where Self.[Chain]Next : Chain>
27:17 R <Self where Self == Self.[Loop]Next.[Loop]Next, Self.[Loop]Next : Loop>
28:17 R <Self where Self.[Idem]Sub : Idem, Self.[Idem]Sub == Self.[Idem]Sub.[Idem]Sub, Self.[Idem]V == Self.[Idem]Sub.[Idem]V>
29:17 R <Self where Self.[Fix]A == Box2<Self.[Fix]B>>
30:15 <τ_0_0>
31:17 R <Self where Self.[Known]A == Int, Self.[Known]B : Q, Self.[Known]B.[Q]A == Int>
32:17 R <Self where Self.[Sup]A : C, Self.[Sup]B : AnyObject>
33:13 <τ_0_0 where τ_0_0 : Chain, τ_0_0 == τ_0_0.[Chain]Next.[Chain]Next>
34:13 <τ_0_0 where τ_0_0 : Chain, τ_0_0 == τ_0_0.[Chain]Next>
35:13 <τ_0_0 where τ_0_0 : Chain, τ_0_0.[Chain]Next.[Chain]Next.[Chain]V : P>
36:13 <τ_0_0 where τ_0_0 : Loop, τ_0_0.[Loop]Next.[Loop]V : P>
37:13 <τ_0_0 where τ_0_0 : Loop, τ_0_0.[Loop]V : P>
38:13 <τ_0_0, τ_0_1 where τ_0_0 : Loop, τ_0_1 == τ_0_0.[Loop]Next>
39:13 <τ_0_0, τ_0_1 where τ_0_0 : Loop, τ_0_1 : Loop, τ_0_1.[Loop]V == τ_0_0.[Loop]Next.[Loop]V>
40:13 <τ_0_0 where τ_0_0 : Idem, τ_0_0.[Idem]V : P>
41:13 <τ_0_0 where τ_0_0 : Idem, τ_0_0.[Idem]Sub : P>
42:13 <τ_0_0 where τ_0_0 : Idem, τ_0_0 == τ_0_0.[Idem]Sub>
43:13 <τ_0_0, τ_0_1 where τ_0_0 : Idem, τ_0_1 : Idem, τ_0_0.[Idem]Sub == τ_0_1.[Idem]Sub>
44:13 <τ_0_0 where τ_0_0 : Fix>
45:13 <τ_0_0 where τ_0_0 : Fix, τ_0_0.[Fix]B == Int>
46:13 <τ_0_0, τ_0_1 where τ_0_0 : Fix, τ_0_1 : Fix, τ_0_0.[Fix]B == τ_0_1.[Fix]B>
47:13 <τ_0_0 where τ_0_0 : Known>
48:13 <τ_0_0, τ_0_1 where τ_0_0 : Known, τ_0_1 : Q, τ_0_1.[Q]A == Int>
49:13 <τ_0_0 where τ_0_0 : Known, τ_0_0.[Known]B.[Q]B == Int>
50:13 <τ_0_0 where τ_0_0 : Sup>
51:13 <τ_0_0 where τ_0_0 : Sup, τ_0_0.[Sup]A : D>
52:13 <τ_0_0 where τ_0_0 : Sup, τ_0_0.[Sup]B : C>
53:13 <τ_0_0 where τ_0_0 : Sup>
54:13 <τ_0_0 where τ_0_0 : PCls>
55:13 <τ_0_0 where τ_0_0 : D, τ_0_0 : PCls>
56:13 <τ_0_0 where τ_0_0 : PCls>
58:13 <τ_0_0, τ_0_1 where τ_0_0 == Conf, τ_0_1 : Q, τ_0_1.[Q]A == Int>
59:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Q, τ_0_0.[Q]A == Conf, τ_0_1.[Q]A == Conf>
60:13 <τ_0_0, τ_0_1, τ_0_2 where τ_0_0 : Q, τ_0_1 == τ_0_2, τ_0_0.[Q]A == Box<τ_0_1>>
61:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Q, τ_0_0.[Q]A == Box<Int>, τ_0_1.[Q]A == Box<Int>, τ_0_1.[Q]B == Int>
62:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Q, τ_0_1 == τ_0_0.[Q]A, τ_0_1.[Q]A == Int, τ_0_1.[Q]B : P>
63:13 <τ_0_0, τ_0_1, τ_0_2 where τ_0_0 : Q, τ_0_1 : Q, τ_0_1 == τ_0_0.[Q]A, τ_0_2 : Q, τ_0_0.[Q]A == τ_0_2.[Q]A, τ_0_1.[Q]A == Int>
64:13 <τ_0_0, τ_0_1, τ_0_2 where τ_0_0 : Q, τ_0_1 : Q, τ_0_2 : Q, τ_0_0.[Q]A == Int, τ_0_1.[Q]A == Int, τ_0_2.[Q]A == Int>
65:13 <τ_0_0, τ_0_1, τ_0_2 where τ_0_0 == τ_0_1, τ_0_1 == τ_0_2>
66:13 <τ_0_0, τ_0_1 where τ_0_0 : P, τ_0_0 : P2, τ_0_0 == τ_0_1>
67:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_0 == τ_0_1, τ_0_0.[Q]A : P, τ_0_0.[Q]B : P>
68:13 <τ_0_0 where τ_0_0 : Q, τ_0_0.[Q]A : Q, τ_0_0.[Q]B : P, τ_0_0.[Q]B == τ_0_0.[Q]A.[Q]A, τ_0_0.[Q]A.[Q]B == Int>
69:13 <τ_0_0, τ_0_1 where τ_0_0 : E<τ_0_1>, τ_0_1 : P>
70:13 <τ_0_0, τ_0_1 where τ_0_0 : E<Int>, τ_0_1 == Int>
71:13 <τ_0_0 where τ_0_0 : C, τ_0_0 : P>
72:13 <τ_0_0, τ_0_1 where τ_0_0 : D, τ_0_0 == τ_0_1>
73:13 <τ_0_0, τ_0_1 where τ_0_0 : Sequence, τ_0_1 : Sequence, τ_0_0.[Sequence]Element == τ_0_1.[Sequence]Element>
74:13 <τ_0_0, τ_0_1 where τ_0_0 : Collection, τ_0_1 : Collection, τ_0_0.[Collection]SubSequence == τ_0_1.[Collection]SubSequence>
75:13 <τ_0_0, τ_0_1 where τ_0_0 : Collection, τ_0_1 : Collection, τ_0_0.[Sequence]Element == τ_0_1.[Sequence]Element>
76:13 <τ_0_0 where τ_0_0 : Collection, τ_0_0.[Collection]Indices == Range<Int>>
77:13 <τ_0_0 where τ_0_0 : RandomAccessCollection, τ_0_0.[Sequence]Element : Collection, τ_0_0.[Collection]Index : Hashable, τ_0_0.[Sequence]Element.[Sequence]Element : Hashable>
78:13 <τ_0_0 where τ_0_0 : Collection, τ_0_0.[Sequence]Element == (Int, τ_0_0.[Collection]Index)>
79:13 <τ_0_0 where τ_0_0 : Collection, τ_0_0.[Collection]SubSequence == ArraySlice<Int>>
80:13 <τ_0_0 where τ_0_0 : BidirectionalCollection, τ_0_0 : MutableCollection, τ_0_0 : RangeReplaceableCollection, τ_0_0.[Sequence]Element : Comparable>
81:13 <τ_0_0 where τ_0_0 : Collection, τ_0_0.[Sequence]Element == Dictionary<τ_0_0.[Collection]Index, τ_0_0.[Collection]SubSequence>, τ_0_0.[Collection]Index : Hashable>
82:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Collection, τ_0_0.[Q]A == τ_0_0.[Q]B, τ_0_0.[Q]B == τ_0_1.[Sequence]Element>
83:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_0 == τ_0_1.[Sequence]Element, τ_0_1 : Sequence>
84:13 <τ_0_0, τ_0_1 where τ_0_0 : Q, τ_0_1 : Sequence, τ_0_0.[Q]A == τ_0_1.[Sequence]Element>
