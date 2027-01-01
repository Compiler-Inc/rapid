// Calls every function of uses.swift and prints what it gives, with the name of the item first. Compiled by stock.
import Foundation

func show<T>(_ name: String, _ values: T...) { for v in values { print(name, type(of: v), v) } }

show("optionalSome", optionalSome(1)); show("optionalModule", optionalModule(2)); show("optionalLet", optionalLet(3))
show("optionalNone", optionalNone(1), optionalNone(2)); show("optionalTwice", optionalTwice("t"))
show("optionalGeneric", optionalGeneric("g")); show("optionalGeneric", optionalGeneric(Optional(4)))
show("resultSuccess", resultSuccess(5)); show("boxSome", boxSome(6)); show("boxPair", boxPair("p")); show("boxPair", boxPair(2.5))
show("boxNone", boxNone()); show("boxEmpty", boxEmpty()); show("boxMake", boxMake("m")); show("boxInit", boxInit(7))
show("boxPlainInit", boxPlainInit(8)); show("boxNested", boxNested(9)); show("boxNestedPlain", boxNestedPlain())
show("boxKind", boxKind("k")); show("boxFunction", boxFunction([1, 2])); show("boxCaseFunction", boxCaseFunction(3))
show("packOf", packOf("o", 1.5)); show("packTwice", packTwice("w")); show("refMade", refMade("r"))
show("madeInit", madeInit(1)); show("literalMember", literalMember())

let values: [Any] = [1, 3, 8, "text", (4, 5), Dog(), Pup(), Cat(), 2.5, Optional<Int>.none as Any, Optional(6) as Any]
for (i, v) in values.enumerated() {
    show("castSwitch \(i)", castSwitch(v)); show("castWhere \(i)", castWhere(v)); show("castIf \(i)", castIf(v))
    show("castGuard \(i)", castGuard(v)); show("castTuple \(i)", castTuple(v, 20)); show("castExistential \(i)", castExistential(v))
    show("castTupleSwitch \(i)", castTupleSwitch(v, 1), castTupleSwitch(1, v), castTupleSwitch(v, "z"))
    show("castGeneric \(i)", castGeneric(v, "g")); show("castGeneric \(i)", castGeneric(v, 11))
    show("castSwitchPlain \(i)", castSwitchPlain(v)); show("castTupleParts \(i)", castTupleParts(v, 1), castTupleParts("a", v), castTupleParts(v, v)); show("castVar \(i)", castVar(v))
    show("castOptional \(i)", castOptional(v)); show("castSome \(i)", castSome(v))
    show("castPayload \(i)", castPayload(.some(v)), castPayload(.pair(v, 5)))
}
show("castOptional", castOptional(nil)); show("castSome", castSome(nil)); show("castPayload", castPayload(.none))
show("castCatchPlain", castCatchPlain { 5 }, castCatchPlain { try fail(1) }, castCatchPlain { try fail(3) }); show("castSame", castSame(1, 2), castSame(1, nil)); show("castSuper", castSuper(Pup()))
show("castFor", castFor(values)); show("castCatch", castCatch(0), castCatch(1), castCatch(2), castCatch(3))
show("castClass", castClass(Pup()), castClass(Dog()), castClass(Cat()), castClass(Animal()))

for n in -1..<4 {
    show("chooseInt", chooseInt(n)); show("chooseDouble", chooseDouble(n)); show("chooseMixed", chooseMixed(n))
    show("chooseString", chooseString(n)); show("chooseNil", chooseNil(n)); show("chooseNilFirst", chooseNilFirst(n))
    show("chooseNested", chooseNested(n)); show("chooseNestedMixed", chooseNestedMixed(n))
    show("chooseOptional", chooseOptional(n, nil), chooseOptional(n, 40)); show("chooseOptionalWanted", chooseOptionalWanted(n))
    show("chooseOptionalTwice", chooseOptionalTwice(n, nil), chooseOptionalTwice(n, 40)); show("chooseClass", chooseClass(n))
    show("chooseClassOptional", chooseClassOptional(n, nil), chooseClassOptional(n, Dog())); show("chooseSubclass", chooseSubclass(n))
    show("chooseAny", chooseAny(n)); show("chooseAnyText", chooseAnyText(n, "s")); show("chooseAnyNested", chooseAnyNested(n))
    show("chooseAnyOptional", chooseAnyOptional(n, nil), chooseAnyOptional(n, 40)); show("chooseExistential", chooseExistential(n, "four"))
    show("chooseCharacter", chooseCharacter(n)); show("chooseSmall", chooseSmall(n)); show("chooseArray", chooseArray(n))
    show("chooseTuple", chooseTuple(n)); show("chooseVar", chooseVar(n)); show("chooseOperand", chooseOperand(n)); show("chooseMember", chooseMember(n))
    show("chooseBoxedOptional", chooseBoxedOptional(n, nil), chooseBoxedOptional(n, 40)); show("chooseOptionalBoxed", chooseOptionalBoxed(n, nil), chooseOptionalBoxed(n, 40))
    show("chooseLiteralBoxed", chooseLiteralBoxed(n, nil), chooseLiteralBoxed(n, 40))
    show("chooseBoxed", chooseBoxed(n, nil), chooseBoxed(n, 40)); show("chooseTupleMixed", chooseTupleMixed(n)); show("chooseTupleWanted", chooseTupleWanted(n))
    show("chooseResult", chooseResult(n)); show("chooseArgument", chooseArgument(n)); show("chooseDefault", chooseDefault(n))
    show("chooseClosure", chooseClosure(n)); show("chooseFunctions", chooseFunctions(n))
    show("wantedClass", wantedClass(n)); show("wantedOptional", wantedOptional(n, nil), wantedOptional(n, 6)); show("wantedDouble", wantedDouble(n, 7.5))
    show("wantedArray", wantedArray(n)); show("wantedArrayOfOptional", wantedArrayOfOptional(n, [3, 4])); show("wantedCGFloat", wantedCGFloat(n, 8.5))
    show("wantedTupleOfValue", wantedTupleOfValue(n, (5, 6))); show("wantedGeneric", wantedGeneric(n, "t", nil), wantedGeneric(n, "t", "o"))
    show("wantedMetatype", wantedMetatype(n)); show("wantedMember", wantedMember(n)); show("wantedReturn", wantedReturn(n, nil), wantedReturn(n, 9))
    show("wantedArgument", wantedArgument(n, nil)); show("wantedAssigned", wantedAssigned(n, nil), wantedAssigned(n, 9))
    show("textTry", textTry(n)); show("textTryValue", textTryValue(n)); show("textChoose", textChoose(n))
    show("textChooseMixed", textChooseMixed(n)); show("textSome", textSome(n))
}
show("textMap", textMap(nil), textMap(1)); show("textMapArray", textMapArray([]), textMapArray([1, 2]))
show("besideChain", besideChain(Sized()), besideChain(nil)); show("besideCall", besideCall(Sized(), .a(true)), besideCall(nil, .b))
show("besideCast", besideCast(3), besideCast(2.5), besideCast("x")); show("besideArray", besideArray(["a": 1], [2, 3]), besideArray([:], []))
show("besideText", besideText(Sized(), 1), besideText(nil, 1)); show("besideTry", besideTry(true), besideTry(false))
show("stringLiterals", stringLiterals()); show("stringLast", stringLast()); show("stringNested", stringNested()); show("stringStatements", stringStatements())
show("pathAsked", pathAsked(["a", "b"], [Sized(), Sized()])); show("pathOptional", pathOptional())
for e: any Error in [Missing.at(4), Missing.at(12), Missing.at(1), Missing.named(name: "n", code: 2), Missing.closed, Generic<Int>.one(8), Generic<String>.one("s"), Missing.Deep()] { show("catchCase", catchCase(e)) }
show("matchCase", matchCase(Missing.at(1), .at(2)), matchCase(Missing.Deep(), nil), matchCase(Missing.closed, .closed)); show("builderOverload", builderOverload())
show("besideOpen", besideOpen(.a(true)), besideOpen(.b)); show("besideGeneric", besideGeneric(Sized(), 1.5)); show("besideKnown", besideKnown(Keeper(), Sized(), 1.5)); show("besideRival", besideRival([])); show("besideRivalOwn", besideRivalOwn(Sized())); show("besideRivalGlobal", besideRivalGlobal())
show("besideDefault", besideDefault(Lister())); show("besideDefaultOwn", besideDefaultOwn(Lister())); show("besideDefaultAny", besideDefaultAny(Lister<Rated>())); show("besideDefaultWhole", besideDefaultWhole(Lister()))
