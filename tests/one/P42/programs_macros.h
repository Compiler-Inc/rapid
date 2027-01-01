/* Programs like those of programs_expand.h that use macros of the libraries. */
{.name = "checks", .caps = "macros", .testing = true, .files = {
"import Testing\n"
"import Foundation\n"
"struct Gone: Error {}\n"
"#expect(over(2), \"fine\")\n"
"print(try value(3))\n"
"do { _ = try value(nil) } catch { print(String(describing: error).components(separatedBy: \", sourceLocation\")[0]) }\n"
"print(#expect(throws: Gone.self) { throw Gone() } as Any, try #require(throws: Gone.self) { throw Gone() })\n",
"import Testing\n"
"/* the text of a check starts further on in this file */\n"
"func over(_ a: Int) -> Bool { a > 1 }\n"
"func value(_ a: Int?) throws -> Int { try #require(a, \"no value\") }\n"}},
{.name = "the errors that checks give", .caps = "derived macros", .testing = true, .files = {
"import Testing\n"
"enum Gone: Error { case a, b }\n"
"func shown<T>(_ x: T) { print(T.self, x) }\n"
"func shown<T>(_ x: T?) { print(\"optional\", T.self, x as Any) }\n"
"func f() throws {\n"
"  let a = try #require(throws: Gone.self) { throw Gone.a }\n"
"  shown(a)\n"
"  let b = try #require { throw Gone.b } throws: { _ in true }\n"
"  print(type(of: b), b)\n"
"  shown(try #require(throws: (any Error).self) { throw Gone.a })\n"
"  shown(#expect(throws: Gone.self) { throw Gone.b })\n"
"  try #require(throws: Gone.a) { throw Gone.a }\n"
"  _ = try #require(throws: Gone.b) { throw Gone.b }\n"
"  if a == .a { try #require(throws: Gone.a) { throw Gone.a } }\n"
"  let x = [Int?.none, 1]\n"
"  shown(try #require(x.last))\n"
"  shown(try #require(x.last as (Int?)?))\n"
"}\n"
"try f()\n"}},
{.name = "a macro that is only declared", .caps = "macros", .testing = true, .files = {
"import Testing\n"
"@freestanding(expression) macro twice(_ x: Int, at: SourceLocation = #_sourceLocation) -> Int = #externalMacro(module: \"Own\", type: \"Twice\")\n"
"@freestanding(expression) macro again(_ x: Int) -> Int = #twice(x)\n"
"@attached(peer) macro Noted() = #externalMacro(module: \"Own\", type: \"Noted\")\n"
"#expect(one == 1)\n"
"print(one)\n",
"@freestanding(expression) macro thrice(_ x: Int) -> Int = #externalMacro(module: \"Own\", type: \"Thrice\")\n"
"let one = 1\n"}},
{.name = "predicates and expressions", .caps = "macros", .files = {
"import Foundation\n"
"struct Point { var n: Int, tag: String? }\n"
"let all = [Point(n: 1, tag: nil), Point(n: 2, tag: \"b\"), Point(n: 3, tag: \"cc\")]\n"
"let limit = 1\n"
"print(try all.filter(#Predicate { $0.n > limit && $0.tag?.count == 2 }).map(\\.n))\n"
"print(try more.evaluate(all[1]), try doubled.evaluate(all[2]))\n",
"import Foundation\n"
"struct Predicate { var other = 1 }\n"
"func Expression() {}\n"
"let more = #Foundation::Predicate<Point> { p in p.n == 2 }\n"
"let doubled = #Expression<Point, Int> { p in p.n * 2 }\n"}},
{.name = "places of the testing library", .caps = "macros", .testing = true, .files = {
"import Testing\n"
"func here(_ at: SourceLocation = #_sourceLocation) -> Int { at.line }\n"
"let at = #_sourceLocation\n"
"print(at.line > 0, (#Testing::_sourceLocation).line > 0, here() > 0) /* the lines of the printed tree are others */\n"}},
{.name = "a playground", .caps = "macros", .only_built = true, .files = {
"import Playgrounds\n"
"#Playground { print(1) }\n"
"#Playground(\"two\") {\n  let a = 2\n  print(a)\n}\n"
"print(\"not run\")\n"}},
{.name = "the macro of a library under another name", .caps = "macros", .files = {
"import Foundation\n"
"print(try matching.evaluate(3), try matching.evaluate(4))\n",
"import Foundation\n"
"let matching = #matcher<Int> { $0 == 3 }\n",
"import Foundation\n"
"@freestanding(expression) macro matcher<each Input>(_ body: (repeat each Input) -> Bool) -> Predicate<repeat each Input>\n"
"  = #externalMacro(module: \"FoundationMacros\", type: \"PredicateMacro\")\n"}},
