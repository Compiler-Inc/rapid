1:17 R <Self>
2:17 R <Self where Self : P>
3:17 R <Self>
4:17 R <Self where Self == Self.[Tree]Leaf.[LeafOf]Owner, Self.[Tree]Leaf : LeafOf, Self.[Tree]V == Self.[Tree]Leaf.[LeafOf]W>
5:17 R <Self where Self == Self.[LeafOf]Owner.[Tree]Leaf, Self.[LeafOf]Owner : Tree>
6:17 R <Self where Self == Self.[M1]X.[M2]Y, Self.[M1]K : P, Self.[M1]K == Self.[M1]X.[M2]K, Self.[M1]X : M2>
7:17 R <Self where Self == Self.[M2]Y.[M1]X, Self.[M2]Y : M1>
8:17 R <Self where Self.[N1]K : P, Self.[N1]X : N2>
9:17 R <Self where Self.[N2]Y : N1, Self.[N2]Y.[N1]K : P2>
10:17 R <Self where Self : Q, Self.[Q]A : P2, Self.[Q]A == Self.[Q]B>
11:17 R <Self where Self : Refine>
12:17 R <Self where Self : Q, Self.[Q]A == Self.[Same2]C>
13:17 R <Self where Self.[Self1]S : Self1, Self.[Self1]S == Self.[Self1]S.[Self1]S, Self.[Self1]T : Self1, Self.[Self1]S.[Self1]S == Self.[Self1]T.[Self1]S>
14:17 R <Self where Self : Self1, Self.[Self1]S == Self.[Self1]T>
15:17 R <Self where Self : Self1, Self.[Self1]T : Self2>
16:17 R <Self where Self : AnyObject, Self.[Cls]D : AnyObject>
17:17 R <Self where Self.[Inv]F : P3, Self : ~Copyable, Self.[Inv]E : ~Copyable, Self.[Inv]F : ~Copyable>
18:17 R <Self where Self : ~Copyable>
21:17 R <Self where Self : Q, Self.[Q]A : K, Self.[Q]B == Int>
22:17 R <Self where Self : Collection, Self.[Sequence]Element : Q, Self.[Collection]Index == Self.[Sequence]Element.[Q]A>
23:17 R <Self where Self : Collection, Self == Self.[Collection]SubSequence>
24:17 R <Self where Self : RandomAccessCollection, Self.[Collection]Indices == Range<Int>>
25:13 <τ_0_0 where τ_0_0 : Tree, τ_0_0.[Tree]V : P>
26:13 <τ_0_0, τ_0_1 where τ_0_0 : Tree, τ_0_1 == τ_0_0.[Tree]Leaf>
27:13 <τ_0_0, τ_0_1 where τ_0_0 : Tree, τ_0_1 == τ_0_0.[Tree]Leaf>
28:13 <τ_0_0 where τ_0_0 : M1, τ_0_0.[M1]K : P2>
29:13 <τ_0_0, τ_0_1 where τ_0_0 : M1, τ_0_1 : M2, τ_0_0.[M1]K == τ_0_1.[M2]K>
30:13 <τ_0_0 where τ_0_0 : N1, τ_0_0.[N1]X.[N2]Y.[N1]X.[N2]L : P>
31:13 <τ_0_0 where τ_0_0 : Refine>
32:13 <τ_0_0 where τ_0_0 : Refine2>
33:13 <τ_0_0 where τ_0_0 : Same2, τ_0_0.[Q]A : P>
34:13 <τ_0_0 where τ_0_0 : Same2, τ_0_0.[Q]A == Int>
35:13 <τ_0_0 where τ_0_0 : Self2, τ_0_0.[Self1]S : P>
36:13 <τ_0_0 where τ_0_0 : Self3, τ_0_0.[Self1]S.[Self1]T : P>
37:13 <τ_0_0, τ_0_1 where τ_0_0 : Self1, τ_0_1 : Self1, τ_0_0.[Self1]S == τ_0_1.[Self1]S>
38:13 <τ_0_0 where τ_0_0 : SupQ, τ_0_0.[Q]A : P>
39:13 <τ_0_0 where τ_0_0 : Cls, τ_0_0.[Cls]D : K>
40:13 <τ_0_0 where τ_0_0 : CollOf, τ_0_0.[Collection]Index == Int>
41:13 <τ_0_0 where τ_0_0 : CollSelf, τ_0_0.[Sequence]Element == Int>
42:13 <τ_0_0 where τ_0_0 : CollIdx>
43:13 <τ_0_0, τ_0_1 where τ_0_0 : CollIdx, τ_0_1 : CollSelf, τ_0_1 == τ_0_0.[Collection]SubSequence>
44:13 <each τ_0_0, each τ_0_1 where repeat each τ_0_0 : Q, repeat each τ_0_1 : Q, repeat (each τ_0_0).[Q]A == (each τ_0_1).[Q]A>
45:13 <each τ_0_0 where repeat each τ_0_0 : Collection, repeat each τ_0_0 == (each τ_0_0).[Collection]SubSequence, repeat (each τ_0_0).[Sequence]Element : Hashable>
47:13 <each τ_0_0, each τ_0_1, each τ_0_2 where (repeat (each τ_0_0, each τ_0_1)) : Any, (repeat (each τ_0_1, each τ_0_2)) : Any>
48:13 <τ_0_0, τ_0_1 where τ_0_0 : P3, τ_0_1 : P, τ_0_0 : ~Copyable>
49:13 <τ_0_0 where τ_0_0 : Inv, τ_0_0.[Inv]E : Copyable>
50:13 <τ_0_0 where τ_0_0 : Inv, τ_0_0 : ~Copyable>
51:13 <τ_0_0, τ_0_1 where τ_0_0 : Inv, τ_0_1 == τ_0_0.[Inv]F, τ_0_0 : ~Copyable>
52:17 R <Self where Self.[Source]Output : Stable>
53:17 R <Self where Self : Source, Self == Self.[Source]Output, Self.[Stable]Item : Atom>
54:17 R <Self where Self : Stable, Self == Self.[Stable]Item>
