// Calls every function of uses.swift and prints what it gives, with the name of the item first. Compiled by stock.
import Foundation

func show<T>(_ name: String, _ values: T...) {
    for v in values { print(name, type(of: v), v) }
    if !said.isEmpty { print(name, "said", said.joined(separator: ", ")); said = [] }
}
func attempt(_ name: String, _ body: () throws -> [String]) {
    do { show(name, try body()) } catch { show(name, "\(error)") }
}
let shapes: [Shape] = [.dot, .line(1), .line(4), .line(9), .box(w: 3, h: 2), .box(w: 3, h: 4), .name("nn"), .group([.dot, .name("g")])]

show("fixedArities", fixed0(), fixed1(1), fixed2(2), fixed2Other(3), fixed3("t"), fixed3([1]))
show("variadic", variadic(1), variadic(5)); show("packs", packs(7)); show("packGeneric", packGeneric(1, "b")); show("packGeneric", packGeneric("a", 2.5))
show("partial", partial(1)); show("partialOne", partialOne("p")); show("partialBranches", partialBranches(0), partialBranches(1), partialBranches(2))
show("partialJoined", partialJoined(4)); show("finalByResult", finalByResult(12))
show("expressions", expressions(3)); show("literals", literals()); show("literalsSmall", literalsSmall(5)); show("literalsAlone", literalsAlone())
for n in 0..<4 {
    show("optional", optional(n)); show("optionalTyped", optionalTyped(n)); show("olderIf", olderIf(n)); show("either", either(n)); show("eitherTyped", eitherTyped(n))
    show("chainOpen", chainOpen(n)); show("nestedTyped", nestedTyped(n)); show("loop", loop(n)); show("genericBuilder", genericBuilder(n))
    show("shadow", shadow(n)); show("emptyBranches", emptyBranches(n)); show("conditions", conditions(n))
}
for n in 0..<5 { show("chain3", chain3(n)); show("chain4", chain4(n)); show("chain5", chain5(n)); show("chain5Lines", chain5Lines(n)) }
for s in shapes {
    show("switchPatterns", switchPatterns(s)); show("switchTyped", switchTyped(s))
    for o in [nil, 1, 3] { show("bindings", bindings(o, s)) }
    for n in -1..<3 { show("nested", nested(n, s)) }
}
for (n, t) in [(0, "a"), (2, "a"), (2, "b"), (7, "c"), (12, "z"), (5, "z")] { show("switchValues", switchValues(n, t)) }
show("switchOptional", switchOptional(4), switchOptional(nil)); show("switchOptional", switchOptional("s"))
show("switchCast", switchCast(1), switchCast(1.5), switchCast("s"), switchCast([1]))
show("loopTyped", loopTyped(["a", "b", "c"])); show("loopTyped", loopTyped([Int8]())); show("loopPatterns", loopPatterns([1, nil, 3], ["a": 1, "b": 2]))
show("available", available()); show("availableErased", availableErased(3)); show("unavailable", unavailable(1), unavailable(2)); show("unavailableElse", unavailableElse(1)); show("finalResult", finalResult())
show("doBlock", doBlock(1)); show("doTyped", doTyped(1)); show("locals", locals(3)); show("localsOnly", localsOnly(3))
for n in 0..<5 { attempt("throwing") { try throwing(n) }; attempt("throwInside") { try throwInside(n) }; show("throwingClosure", throwingClosure(n)) }
for n in 1..<4 {
    do { show("waiting", try await waiting(n)) } catch { show("waiting", "\(error)") }
    do { show("waitingClosure", try await waitingClosure(n)) } catch { show("waitingClosure", "\(error)") }
}
for n in 1..<3 {
    show("closure", closure(n)); show("closureParameters", closureParameters(n)); show("closureNested", closureNested(n)); show("closureTree", closureTree(n)); show("closureTwo", closureTwo(n))
    show("closureInit", closureInit(n)); show("memberwise", memberwise(n)); show("closureReturn", closureReturn(n)); show("closureValue", closureValue(n)); show("overloads", overloads(n))
    show("genericBuilderClosure", genericBuilderClosure(n)); show("localFunction", localFunction(n)); show("explicitReturn", explicitReturn(n)); show("manyComponents", manyComponents(n))
}
let kept = closureEscaping(1); show("closureEscaping", kept(), kept())
var animal: Animal? = Animal(); let weakly = closureCaptureList(animal!); show("closureCaptureList", weakly()); animal = nil; show("closureCaptureList", weakly())
show("genericBuilderOfT", genericBuilderOfT(1, 2), genericBuilderOfT(2, 1)); show("genericBuilderOfT", genericBuilderOfT("b", "a"))
var holder = Holder(2) { "held" }
show("property", holder.property); show("propertyStatic", Holder.propertyStatic); show("propertyGlobal", propertyGlobal); show("subscriptGetter", holder[3, "s"])
show("propertyGetSet", holder.propertyGetSet); holder.propertyGetSet = 7; show("propertyGetSet", holder.n); holder.propertyGetSet += 1; show("propertyGetSet", holder.n)
show("mutating", holder.mutating()); show("mutating", holder.n)
show("subscriptGeneric", Bag(items: [1, 2])[times: 2]); show("genericMember", Bag(items: ["a", "b"]).genericMember([1.5, 2]))
show("override", Animal().legs(), Dog().legs(), (Dog() as Animal).legs(), Bird().legs())
var number = 1; show("defaultArgument", defaultArgument(), defaultArgument(1, "given")); for _ in 0..<3 { show("inoutParameter", inoutParameter(&number)) }; show("inoutParameter", number)
show("explicitReturnInClosure", explicitReturnInClosure(1)); show("emptyBodies", emptySum()); show("emptyBodies", emptyTree()); show("emptyBodies", emptyClosures())

show("takesInType", TakesInType().a); show("takesInExtension", Bare().a); show("takesImplied", TakesImplied().a, Bare2().a); show("takesFirstImplied", Bare4().a); show("takesFromTwo", TakesFromTwo().a); show("takesFirstOfTwo", TakesFirstOfTwo().a)
show("takesMembers", TakesMembers().f(1), TakesMembers().f("s"), TakesMembers.make(), TakesMembers()[0], TakesMembers()[2]); show("takesGeneric", TakesGeneric(t: 4).a)
show("takesAssociated", TakesAssociated(n: 1).body); show("takesAssociated", TakesAssociated(n: 2).body); show("takesAssociated", TakesAssociated2(n: 3).body)
show("takesClass", TakesClass().a, TakesClassSub().a, (TakesClassSub() as any Summed).a, TakesClassLate().a); show("takesOwn", TakesOwn().a, TakesOwnOfTwo().a)
show("keepsInExtension", StatedByType().a); show("keepsInType", MemberInType().a); show("keepsImpliedElsewhere", Bare3().a); show("keepsReturn", KeepsReturn().a); show("keepsOverride", KeepsOverride().legs()); show("keepsParameter", keepsParameter(KeepsParameter(), KeepsParameter(), 5)); show("keepsDefault", KeepsDefault().a)
show("requirementCall", requirementCall(TakesInType(), TakesMembers(), TakesAssociated2(n: 3)))

show("viewOne", kind(viewOne())); show("viewSeveral", kind(viewSeveral(1))); show("viewNothing", kind(viewNothing())); show("viewIf", kind(viewIf(1))); show("viewIfElse", kind(viewIfElse(1)))
show("viewIfLet", kind(viewIfLet("s"))); show("viewSwitch", kind(viewSwitch(.dot))); show("viewStacks", viewStacks(2)); show("viewForEach", viewForEach(["a"]))
show("viewBody", kind(ViewBody(n: 2).body)); show("viewBodyInExtension", kind(ViewBodyInExtension(on: true).body)); show("viewParts", kind(ViewParts(n: 1).top), kind(ViewParts(n: 1).bottom(1)), kind(ViewParts(n: 1).body))
show("viewCard", viewCard(2)); show("viewModifier", viewModifier()); show("viewAvailable", kind(viewAvailable())); show("viewReturn", kind(viewReturn(1)), kind(viewReturn(2)))
show("viewGroups", viewGroups(1)); show("viewOverlay", viewOverlay(1))
