func v1() -> ReferenceWritableKeyPath<Wide, Int> { \Wide.v1 }
func c() -> KeyPath<Wide, Int> { \Wide.c }
func at(_ i: Int) -> ReferenceWritableKeyPath<Wide, Int> { \Wide[i] }
func v2() -> ReferenceWritableKeyPath<Wide, String> { \Wide.v2 }
func o() -> KeyPath<Wide, Int> { \Wide.o }
func observed() -> ReferenceWritableKeyPath<Wide, Int> { \Wide.observed }
func v3() -> ReferenceWritableKeyPath<Wide, Int> { \Wide.v3 }
func plain() -> ReferenceWritableKeyPath<Wide, Int8> { \Wide.plain }
func subV1() -> ReferenceWritableKeyPath<WideSub, Int> { \WideSub.v1 }
func subV2() -> ReferenceWritableKeyPath<WideSub, String> { \WideSub.v2 }
func subExtra() -> ReferenceWritableKeyPath<WideSub, Int> { \WideSub.extra }
func subPlain() -> ReferenceWritableKeyPath<WideSub, Int8> { \WideSub.plain }
func lastV2() -> ReferenceWritableKeyPath<WideLast, String> { \WideLast.v2 }
func lastV3() -> ReferenceWritableKeyPath<WideLast, Int> { \WideLast.v3 }
func lastThird() -> ReferenceWritableKeyPath<WideLast, String> { \WideLast.third }
func lastMore() -> ReferenceWritableKeyPath<WideLast, String> { \WideLast.more }
func lastAct() -> ReferenceWritableKeyPath<WideLast, () -> Int> { \WideLast.act }
func lastUp() -> ReferenceWritableKeyPath<WideLast, Wide?> { \WideLast.up }
func below<T: WideSub>(_: T.Type) -> ReferenceWritableKeyPath<T, String> { \T.v2 }
func belowPlain<T: WideSub>(_: T.Type) -> ReferenceWritableKeyPath<T, Int8> { \T.plain }
func generalT<T, U: Hashable>(_: T.Type, _: U.Type) -> ReferenceWritableKeyPath<General<T, U>, T> { \General<T, U>.t }
func generalU<T, U: Hashable>(_: T.Type, _: U.Type) -> ReferenceWritableKeyPath<General<T, U>, U> { \General<T, U>.u }
func generalSize<T, U: Hashable>(_: T.Type, _: U.Type) -> KeyPath<General<T, U>, Int> { \General<T, U>.size }
func generalId<T, U: Hashable>(_: T.Type, _: U.Type) -> KeyPath<General<T, U>, Int> { \General<T, U>.id }
func specialOwn() -> ReferenceWritableKeyPath<Special, Int> { \Special.own }
func agentId() -> KeyPath<Agent, Int> { \Agent.id }
func agentName() -> KeyPath<Agent, String> { \Agent.name }
func agentShown() -> KeyPath<Agent, String> { \Agent.shown }
func gagentT<T: Sendable>(_: T.Type) -> KeyPath<GAgent<T>, T> { \GAgent<T>.t }
func gagentId<T: Sendable>(_: T.Type) -> KeyPath<GAgent<T>, Int> { \GAgent<T>.id }
func stStored() -> ReferenceWritableKeyPath<St.Type, Int> { \St.Type.stored }
func stMade() -> ReferenceWritableKeyPath<St.Type, String> { \St.Type.made }
func metaShared() -> ReferenceWritableKeyPath<WideSub.Type, Int> { \WideSub.Type.shared }
