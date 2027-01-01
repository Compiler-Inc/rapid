2:17 R <Self>
3:17 R <Self where Self.[Seq]Element == Self.[Seq]Iterator.[Iter]Element, Self.[Seq]Iterator : Iter>
4:17 R <Self where Self : Seq, Self.[Seq]Element == Self.[Coll]Sub.[Seq]Element, Self.[Coll]Index : Equatable, Self.[Coll]Index == Self.[Coll]Sub.[Coll]Index, Self.[Coll]Sub : Coll, Self.[Coll]Sub == Self.[Coll]Sub.[Coll]Sub>
9:17 R <Self where Self : Coll, Self.[Coll]Sub : Bidi>
10:15 <τ_0_0 where τ_0_0 : Coll>
10:66 <τ_0_0 where τ_0_0 : Coll>
11:17 R <Self where Self == Self.[Cases]All.[Seq]Element, Self.[Cases]All : Coll>
12:17 R <Self where Self == Self.[CasesTurned]All.[Seq]Element, Self.[CasesTurned]All : Coll>
13:17 R <Self where Self : Cases, Self : CasesTurned, Self == Self.[MoreCases]Other.[Seq]Element, Self.[MoreCases]Other : Coll>
15:13 <τ_0_0 where τ_0_0 : Coll, τ_0_0.[Seq]Iterator == IndexIter<τ_0_0>>
16:13 <τ_0_0 where τ_0_0 : Coll, τ_0_0.[Seq]Iterator == IndexIter<τ_0_0>>
17:13 <τ_0_0 where τ_0_0 : Coll, τ_0_0.[Seq]Element : Hashable, τ_0_0.[Seq]Iterator == IndexIter<τ_0_0>>
18:13 <τ_0_0 where τ_0_0 : Bidi, τ_0_0.[Seq]Iterator == IndexIter<τ_0_0>, τ_0_0.[Coll]Sub.[Seq]Iterator == IndexIter<τ_0_0.[Coll]Sub>>
19:13 <τ_0_0 where τ_0_0 : Coll, τ_0_0 == τ_0_0.[Coll]Sub, τ_0_0.[Seq]Iterator == IndexIter<τ_0_0>>
20:13 <τ_0_0 where τ_0_0 : Coll, τ_0_0.[Seq]Iterator == IndexIter<τ_0_0.[Coll]Sub>>
21:13 <τ_0_0, τ_0_1 where τ_0_0 : Coll, τ_0_1 : Coll, τ_0_0.[Seq]Element == Int, τ_0_0.[Seq]Iterator == IndexIter<τ_0_1>>
22:13 <τ_0_0 where τ_0_0 : Cases>
23:13 <τ_0_0 where τ_0_0 : Cases, τ_0_0.[Cases]All == Array<τ_0_0>>
24:13 <τ_0_0 where τ_0_0 : MoreCases, τ_0_0.[Cases]All == τ_0_0.[MoreCases]Other>
25:13 <τ_0_0 where τ_0_0 : Cases, τ_0_0 : CasesTurned>
26:41 <τ_0_0>
27:42 <τ_0_0>
28:46 <τ_0_0>
29:47 <τ_0_0>
