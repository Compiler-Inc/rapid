#include "../compiler/stdlib_emit.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Editing fixtures. */
static void test_editing(FILE *swift) {
    fputs(
        "@_silgen_name(\"rapidc_se_array_remove_last\")\n"
        "func editLast<T>(_ data: inout [T]) -> T\n"
        "@_silgen_name(\"rapidc_se_array_pop_last\")\n"
        "func editPopped<T>(_ data: inout [T]) -> T?\n"
        "@_silgen_name(\"rapidc_se_array_remove_at\")\n"
        "func editRemove<T>(_ data: inout [T], _ index: Int) -> T\n"
        "@_silgen_name(\"rapidc_se_array_insert\")\n"
        "func editInsert<T>(_ data: inout [T], _ value: T, _ index: Int)\n"
        "@_silgen_name(\"rapidc_se_array_sort\")\n"
        "func editSort<T: Comparable>(_ data: inout [T])\n"
        "@_silgen_name(\"rapidc_se_array_sort_by\")\n"
        "func editSortBy<T>(_ data: inout [T], _ lt: (T,T)->Bool)\n"
        "@_silgen_name(\"rapidc_se_array_sorted_default\")\n"
        "func editSorted<T: Comparable>(_ data: [T]) -> [T]\n"
        "@_silgen_name(\"rapidc_se_array_sorted_by\")\n"
        "func editSortedBy<T>(_ data: [T], _ lt: (T,T)->Bool) -> [T]\n"
        "@_silgen_name(\"rapidc_se_array_sort_by_throwing\")\n"
        "func editSortTry<T>(_ data: inout [T], _ lt: (T,T)throws->Bool) throws\n"
        "@_silgen_name(\"rapidc_se_array_sorted_by_throwing\")\n"
        "func editSortedTry<T>(_ data: [T], _ lt: (T,T)throws->Bool) throws -> [T]\n"
        "\n"
        "private struct Edited: Comparable {\n"
        "    let key: Int\n"
        "    let order: Int\n"
        "    let name: String\n"
        "    let vector: SIMD4<Int64>\n"
        "    static func < (a: Edited, b: Edited) -> Bool {\n"
        "        a.key == b.key ? a.order < b.order : a.key < b.key\n"
        "    }\n"
        "}\n"
        "private enum EditStop: Error { case reached(Int) }\n"
        "private final class EditToken {}\n"
        "private struct EditEmpty {}\n"
        "\n"
        "private struct EditBlock<T> {\n"
        "    let bytes: (T,T,T,T,T,T,T,T)\n"
        "    init(_ value: T) { bytes = (value,value,value,value,value,value,value,value) }\n"
        "}\n"
        "\n"
        "private struct EditBig {\n"
        "    let token: EditToken\n"
        "    let block = EditBlock(EditBlock(EditBlock(SIMD64<UInt8>(repeating: 107))))\n"
        "}\n"
        "\n"
        "@inline(never)\n"
        "private func exerciseBig(_ value: EditToken) {\n"
        "    precondition(MemoryLayout<EditBig>.size > 32768)\n"
        "    var array: [EditBig] = []\n"
        "    editInsert(&array, EditBig(token: value), 0)\n"
        "    let copy = array\n"
        "    editInsert(&array, copy[0], 0)\n"
        "    let out = editRemove(&array, 1)\n"
        "    precondition(out.block.bytes.7.bytes.7.bytes.7[63] == 107)\n"
        "    precondition(out.token === value && editLast(&array).token === value)\n"
        "    precondition(copy.count == 1 && copy[0].token === value && array.isEmpty)\n"
        "}\n"
        "\n"
        "@inline(never)\n"
        "private func exerciseEdits<T: Equatable>(_ sample: [T]) {\n"
        "    var actual: [T] = [], expected: [T] = []\n"
        "    for (i, value) in sample.enumerated() {\n"
        "        let at = (i * 37) % (i + 1)\n"
        "        let before = actual\n"
        "        editInsert(&actual, value, at)\n"
        "        precondition(before == expected)\n"
        "        expected.insert(value, at: at)\n"
        "        precondition(actual == expected)\n"
        "    }\n"
        "    while !expected.isEmpty {\n"
        "        let index = expected.count / 2\n"
        "        switch expected.count % 3 {\n"
        "        case 0: precondition(editRemove(&actual, index) == expected.remove(at: index))\n"
        "        case 1: precondition(editLast(&actual) == expected.removeLast())\n"
        "        default: precondition(editPopped(&actual) == expected.popLast())\n"
        "        }\n"
        "        precondition(actual == expected)\n"
        "    }\n"
        "    precondition(editPopped(&actual) == nil)\n"
        "}\n"
        "\n"
        "@inline(never)\n", swift);
    fputs(
        "private func exerciseReferences() -> EditToken {\n"
        "    let value = EditToken()\n"
        "    exerciseBig(value)\n"
        "    var original: [Any] = [\"unchanged\", value]\n"
        "    let snapshot = original\n"
        "    editInsert(&original, snapshot[1], 1)\n"
        "    precondition((editRemove(&original, 1) as? EditToken) === value)\n"
        "    precondition((editLast(&original) as? EditToken) === value)\n"
        "    precondition((editPopped(&original) as? String) == \"unchanged\")\n"
        "    precondition(snapshot.count == 2 && (snapshot[1] as? EditToken) === value)\n"
        "    return value\n"
        "}\n"
        "\n"
        "func testEditing() throws {\n"
        "    let records = (0..<137).map { i in\n"
        "        Edited(key: i * 37 % 11, order: i, name: String(repeating: \"v\\(i)\", count: 32),\n"
        "               vector: SIMD4(repeating: Int64(i)))\n"
        "    }\n"
        "    exerciseEdits(records)\n"
        "    exerciseEdits([Int??.some(nil), nil, 1, 2, nil, .some(4)])\n"
        "    exerciseEdits([UInt8.min, 1, 99, 4, UInt8.max])\n"
        "    var empty: [EditEmpty] = []\n"
        "    editInsert(&empty, EditEmpty(), 0)\n"
        "    precondition(editPopped(&empty) != nil && editPopped(&empty) == nil)\n"
        "    weak var lastToken: EditToken?\n"
        "    do {\n"
        "        let token = exerciseReferences()\n"
        "        lastToken = token\n"
        "        precondition(lastToken === token)\n"
        "    }\n"
        "    precondition(lastToken == nil)\n"
        "\n"
        "    var input = Array(records.reversed())\n"
        "    let snapshot = input\n"
        "    let stable = input.sorted { $0.key < $1.key }\n"
        "    precondition(editSorted(input) == input.sorted())\n"
        "    editSort(&input)\n"
        "    precondition(input == snapshot.sorted())\n"
        "    input = snapshot\n"
        "    let sign = input[1].order > 0 ? 1 : -1\n"
        "    let cmp: (Edited, Edited) -> Bool = { sign * $0.key < sign * $1.key }\n"
        "    precondition(editSortedBy(input, cmp) == stable)\n"
        "    editSortBy(&input, cmp)\n"
        "    precondition(input == stable && snapshot == Array(records.reversed()))\n"
        "    let alsoStable = try editSortedTry(snapshot, cmp)\n"
        "    precondition(alsoStable == stable)\n"
        "    try editSortTry(&input) { $0 > $1 }\n"
        "    precondition(input == snapshot.sorted(by: >))\n"
        "    for mode in 0...1 {\n"
        "        input = snapshot\n"
        "        var comparisons = 0\n"
        "        let fail: (Edited, Edited) throws -> Bool = { a, b in\n"
        "            comparisons += 1\n"
        "            if comparisons == 43 { throw EditStop.reached(b.order) }\n"
        "            return a.key < b.key\n"
        "        }\n"
        "        do {\n"
        "            if mode == 0 { try editSortTry(&input, fail) }\n"
        "            else { _ = try editSortedTry(input, fail) }\n"
        "            preconditionFailure(\"comparison error was lost\")\n"
        "        } catch EditStop.reached(let i) {\n"
        "            precondition(records.indices.contains(i) && comparisons == 43)\n"
        "        }\n"
        "        precondition(input.sorted() == records.sorted())\n"
        "        if mode == 1 { precondition(input == snapshot) }\n"
        "    }\n"
        "    var none: [String] = []\n"
        "    try editSortTry(&none) { _,_ in preconditionFailure() }\n"
        "    precondition(editSorted(none).isEmpty)\n"
        "}\n", swift);
}

/* Transforms fixtures. */
static void test_transforms(FILE *swift) {
    fputs(
        "@_silgen_name(\"rapidc_se_array_map_generic\") func txMap<T,U>(_ a: [T], _ f: (T) -> U) -> [U]\n"
        "@_silgen_name(\"rapidc_se_array_filter_generic\") func txFilter<T>(_ a: [T], _ f: (T) -> Bool) -> [T]\n"
        "@_silgen_name(\"rapidc_se_array_reduce_generic\") func txReduce<T,R>(_ a: [T], _ b: R, _ f: (R,T) -> R) -> R\n"
        "@_silgen_name(\"rapidc_se_array_compact_map_generic\") func txCompact<T,U>(_ a: [T], _ f: (T) -> U?) -> [U]\n"
        "@_silgen_name(\"rapidc_se_array_first_where\") func txFirst<T>(_ a: [T], _ f: (T) -> Bool) -> T?\n"
        "@_silgen_name(\"rapidc_se_array_contains_where\") func txContains<T>(_ a: [T], _ f: (T) -> Bool) -> Bool\n"
        "@_silgen_name(\"rapidc_se_array_map_throwing\") func txMapThrow<T,U>(_ a: [T], _ f: (T) throws -> U) throws -> [U]\n"
        "@_silgen_name(\"rapidc_se_array_filter_throwing\") func txFilterThrow<T>(_ a: [T], _ f: (T) throws -> Bool) throws -> [T]\n"
        "@_silgen_name(\"rapidc_se_array_reduce_throwing\") func txReduceThrow<T,R>(_ a: [T], _ b: R, _ f: (R,T) throws -> R) throws -> R\n"
        "@_silgen_name(\"rapidc_se_array_compact_map_throwing\") func txCompactThrow<T,U>(_ a: [T], _ f: (T) throws -> U?) throws -> [U]\n"
        "@_silgen_name(\"rapidc_se_array_first_where_throwing\") func txFirstThrow<T>(_ a: [T], _ f: (T) throws -> Bool) throws -> T?\n"
        "@_silgen_name(\"rapidc_se_array_contains_where_throwing\") func txContainsThrow<T>(_ a: [T], _ f: (T) throws -> Bool) throws -> Bool\n", swift);
    fputs(
        "private struct TransOdd: Equatable {\n"
        "    let a, b, c: UInt8\n"
        "}\n"
        "private struct TransWide: Equatable {\n"
        "    let v: SIMD4<Int64>\n"
        "    let text: String\n"
        "    let tail: UInt8\n"
        "}\n"
        "private final class TransLedger { var live = 0 }\n"
        "private final class TransRef {\n"
        "    let id: Int\n"
        "    let ledger: TransLedger\n"
        "    init(_ id: Int, _ ledger: TransLedger) {\n"
        "        self.id = id\n"
        "        self.ledger = ledger\n"
        "        ledger.live += 1\n"
        "    }\n"
        "    deinit { ledger.live -= 1 }\n"
        "}\n"
        "private final class TransFault: Error {}\n"
        "\n"
        "@inline(never) private func transOwnership(_ ledger: TransLedger, _ stop: Int) throws {\n"
        "    let items = (0..<7).map { TransRef($0, ledger) }\n"
        "    let seed = TransRef(11, ledger)\n"
        "    let fault = TransFault()\n"
        "    for kind in 0..<6 {\n"
        "        var visited = [Int]()\n"
        "        func visit(_ item: TransRef) throws {\n"
        "            visited.append(item.id)\n"
        "            if item.id == stop { throw fault }\n"
        "        }\n"
        "        do {\n"
        "            switch kind {\n"
        "            case 0:\n"
        "                let r = try txMapThrow(items) { item in\n"
        "                    try visit(item)\n"
        "                    return TransRef(item.id + seed.id, ledger)\n"
        "                }\n"
        "                precondition(r.map { $0.id } == Array(11...17))\n"
        "            case 1:\n"
        "                let r = try txFilterThrow(items) { item in\n"
        "                    try visit(item)\n"
        "                    return item.id.isMultiple(of: 2)\n"
        "                }\n"
        "                precondition(r.count == 4 && r[3] === items[6])\n"
        "            case 2:\n"
        "                let r = try txReduceThrow(items, seed) { acc, item in\n"
        "                    try visit(item)\n"
        "                    return TransRef(acc.id + item.id, ledger)\n"
        "                }\n"
        "                precondition(r.id == 32)\n"
        "            case 3:\n"
        "                let r: [TransRef] = try txCompactThrow(items) { item in\n"
        "                    try visit(item)\n"
        "                    return item.id == 1 ? nil : TransRef(item.id, ledger)\n"
        "                }\n"
        "                precondition(r.map { $0.id } == [0, 2, 3, 4, 5, 6])\n"
        "            case 4:\n"
        "                let r = try txFirstThrow(items) { item in\n"
        "                    try visit(item)\n"
        "                    return item.id == 6\n"
        "                }\n"
        "                precondition(r === items.last)\n"
        "            default:\n"
        "                let r = try txContainsThrow(items) { item in\n"
        "                    try visit(item)\n"
        "                    return item.id == 6\n"
        "                }\n"
        "                precondition(r)\n"
        "            }\n"
        "            precondition(stop < 0 && visited == Array(0..<7))\n"
        "        } catch let error as TransFault {\n"
        "            precondition(error === fault && stop >= 0 && visited == Array(0...stop))\n"
        "        }\n"
        "        precondition(items[0].id == 0 && items.last!.id == 6 && seed.id == 11)\n"
        "    }\n"
        "}\n", swift);
    fputs(
        "func testTransforms() throws {\n"
        "    precondition(MemoryLayout<TransOdd>.size == 3 && MemoryLayout<TransWide>.alignment == 16)\n"
        "    let ledger = TransLedger()\n"
        "    for _ in 0..<8 {\n"
        "        for stop in [-1, 0, 3, 6] {\n"
        "            try transOwnership(ledger, stop)\n"
        "            precondition(ledger.live == 0)\n"
        "        }\n"
        "    }\n"
        "    let make: (TransOdd) -> TransWide = {\n"
        "        TransWide(v: SIMD4(Int64($0.a), -12, 0, .max),\n"
        "                  text: String(repeating: \"é🌕\", count: Int($0.a) + 12), tail: $0.c)\n"
        "    }\n"
        "    for count in [0, 1, 2, 7, 31, 129] {\n"
        "        let a = (0..<count).map { TransOdd(a: UInt8($0), b: 41, c: 193) }\n"
        "        let wide = txMap(a, make)\n"
        "        precondition(wide == a.map(make))\n"
        "        let keep: (TransWide) -> Bool = { $0.v[0].isMultiple(of: 3) }\n"
        "        precondition(txFilter(wide, keep) == wide.filter(keep))\n"
        "        let convert: (TransWide) -> String? = { keep($0) ? $0.text : nil }\n"
        "        precondition(txCompact(wide, convert) == wide.compactMap(convert))\n"
        "        let start = make(TransOdd(a: 5, b: 0, c: 1))\n"
        "        func step(_ acc: TransWide, _ item: TransOdd) -> TransWide {\n"
        "            TransWide(v: acc.v &+ make(item).v, text: acc.text + \".\", tail: item.c)\n"
        "        }\n"
        "        precondition(txReduce(a, start, step) == a.reduce(start, step))\n"
        "        precondition(txFirst(wide, keep) == wide.first(where: keep))\n"
        "        precondition(txContains(wide, keep) == wide.contains(where: keep))\n"
        "        precondition(txFirst(wide) { _ in false } == nil)\n"
        "        let folded = try txReduceThrow(a, start, step)\n"
        "        precondition(folded == a.reduce(start, step))\n"
        "        let chopped = try txCompactThrow(wide, convert)\n"
        "        precondition(chopped == wide.compactMap(convert))\n"
        "    }\n"
        "\n"
        "    let nested: [Int?] = [nil, 3, nil, 8]\n"
        "    let compact: [Int?] = txCompact(nested) { $0 == 3 ? nil : .some($0) }\n"
        "    precondition(compact == [nil, nil, 8])\n"
        "    let first: Int?? = txFirst(nested) { $0 == nil }\n"
        "    precondition(first == .some(nil))\n"
        "    let units: [Void] = txMap(nested) { _ in () }\n"
        "    precondition(units.count == nested.count && txFilter(units) { _ in true }.count == units.count)\n"
        "    let inputs = Array(0..<21)\n"
        "    var visits = 0\n"
        "    let found = try txFirstThrow(inputs) { i in\n"
        "        visits += 1\n"
        "        if i > 4 { throw TransFault() }\n"
        "        return i == 4\n"
        "    }\n"
        "    precondition(found == 4 && visits == 5)\n"
        "    let contains = try txContainsThrow(inputs) { i in\n"
        "        visits += 1\n"
        "        if i > 1 { throw TransFault() }\n"
        "        return i == 1\n"
        "    }\n"
        "    precondition(contains && visits == 7)\n"
        "    var changed = inputs\n"
        "    let snapshot = txFilter(changed) { i in\n"
        "        if i == 0 { changed.removeAll() }\n"
        "        return txContains([2, 5, 8]) { $0 == i }\n"
        "    }\n"
        "    precondition(snapshot == [2, 5, 8] && changed.isEmpty)\n"
        "    let nestedMap = txMap(inputs) { i in txReduce([i, 1], 2, +) }\n"
        "    precondition(nestedMap == inputs.map { $0 + 3 })\n"
        "}\n", swift);
}

/* Dictionary fixtures. */

static void test_dictionary(FILE *swift) {
    fputs(
        "@_silgen_name(\"rapidc_se_dict_keys_view\")\n"
        "func sedKeys<K: Hashable, V>(_ d: [K: V]) -> Dictionary<K, V>.Keys\n"
        "@_silgen_name(\"rapidc_se_dict_values_view\")\n"
        "func sedValues<K: Hashable, V>(_ d: [K: V]) -> Dictionary<K, V>.Values\n"
        "@_silgen_name(\"rapidc_se_dict_keys_array\")\n"
        "func sedKeyArray<K: Hashable, V>(_ d: [K: V]) -> [K]\n"
        "@_silgen_name(\"rapidc_se_dict_values_array\")\n"
        "func sedValueArray<K: Hashable, V>(_ d: [K: V]) -> [V]\n"
        "@_silgen_name(\"rapidc_se_dict_merge_in_place\")\n"
        "func sedMerge<K: Hashable, V>(_ d: inout [K: V], _ other: [K: V], _ combine: (V, V) -> V)\n"
        "@_silgen_name(\"rapidc_se_dict_merging\")\n"
        "func sedMerging<K: Hashable, V>(_ d: [K: V], _ other: [K: V], _ combine: (V, V) -> V) -> [K: V]\n"
        "@_silgen_name(\"rapidc_se_dict_merge_in_place_throwing\")\n"
        "func sedTryMerge<K: Hashable, V>(_ d: inout [K: V], _ other: [K: V], _ combine: (V, V) throws -> V) throws\n"
        "@_silgen_name(\"rapidc_se_dict_merging_throwing\")\n"
        "func sedTryMerging<K: Hashable, V>(_ d: [K: V], _ other: [K: V], _ combine: (V, V) throws -> V) throws -> [K: V]\n"
        "@_silgen_name(\"rapidc_se_dict_remove_value\")\n"
        "func sedRemove<K: Hashable, V>(_ d: inout [K: V], _ key: K) -> V?\n"
        "\n"
        "private struct SedKey: Hashable {\n"
        "    let label: String\n"
        "    let path: [Int]\n"
        "    func hash(into hasher: inout Hasher) { hasher.combine(0) }\n"
        "}\n"
        "\n"
        "private enum SedError: Error { case collision(String) }\n", swift);
    fputs(
        "\n"
        "private final class SedCount { var live = 0 }\n"
        "private final class SedItem {\n"
        "    let count: SedCount\n"
        "    init(_ count: SedCount) { self.count = count; count.live += 1 }\n"
        "    deinit { count.live -= 1 }\n"
        "}\n"
        "\n"
        "private func sedReferences(_ count: SedCount) throws {\n"
        "    let item = SedItem(count)\n"
        "    let new = SedItem(count)\n"
        "    var d: [String: SedItem?] = [\"empty\": nil, \"value\": item]\n"
        "    let keys = sedKeys(d)\n"
        "    let values = sedValues(d)\n"
        "    let materialized = sedValueArray(d)\n"
        "    precondition(Array(keys) == sedKeyArray(d))\n"
        "    guard case .some(.none) = sedRemove(&d, \"empty\"),\n"
        "          case .none = sedRemove(&d, \"empty\"),\n"
        "          case .some(.some(let found)) = sedRemove(&d, \"value\")\n"
        "    else { preconditionFailure(\"lost optional payload or tag\") }\n"
        "    precondition(d.isEmpty && found === item && keys.contains(\"value\"))\n"
        "    precondition(values.count == 2 && values.compactMap { $0 }.first === item)\n"
        "    precondition(materialized.count == 2 && materialized.compactMap { $0 }.first === item)\n"
        "\n"
        "    let other: [String: SedItem?] = [\"a\": new]\n"
        "    var source: [String: SedItem?] = [\"a\": item]\n"
        "    let old = source\n"
        "    let result = sedMerging(source, other) { a, _ in a }\n"
        "    sedMerge(&source, other) { _, b in b }\n"
        "    precondition(result[\"a\"]! === item && source[\"a\"]! === new && old[\"a\"]! === item)\n"
        "    let fail = { (a: SedItem?, b: SedItem?) throws -> SedItem? in\n"
        "        precondition(a === item && b === new)\n"
        "        throw SedError.collision(\"token\")\n"
        "    }\n"
        "    var copy = old\n"
        "    do { try sedTryMerge(&copy, other, fail); preconditionFailure() }\n"
        "    catch SedError.collision(\"token\") {}\n"
        "    do { _ = try sedTryMerging(old, other, fail); preconditionFailure() }\n"
        "    catch SedError.collision(\"token\") {}\n"
        "    precondition(copy[\"a\"]! === item)\n"
        "}\n", swift);
    fputs(
        "\n"
        "func testDictionary() throws {\n"
        "    let empty: [SedKey: [String]] = [:]\n"
        "    precondition(sedKeys(empty).isEmpty && sedValues(empty).isEmpty)\n"
        "    precondition(sedKeyArray(empty).isEmpty && sedValueArray(empty).isEmpty)\n"
        "    let prefix = String(repeating: \"dictionary-\", count: 5)\n"
        "    let keys = (0..<40).map { SedKey(label: prefix, path: [$0, $0 * 3]) }\n"
        "    let lhs = Dictionary(uniqueKeysWithValues: (0..<30).map { (keys[$0], [\"old\", String($0)]) })\n"
        "    let rhs = Dictionary(uniqueKeysWithValues: (20..<40).map { (keys[$0], [prefix + String($0)]) })\n"
        "    var d = lhs\n"
        "    let view = sedValues(d)\n"
        "    precondition(Array(sedKeys(d)) == Array(d.keys) && sedKeyArray(d) == Array(d.keys))\n"
        "    precondition(Array(view) == Array(d.values) && sedValueArray(d) == Array(d.values))\n"
        "    precondition(sedRemove(&d, keys[0]) == lhs[keys[0]] && sedRemove(&d, keys[0]) == nil)\n"
        "    precondition(Array(view) == Array(lhs.values) && lhs.count == 30)\n"
        "    let combine = { (old: [String], new: [String]) in old + [prefix] + new }\n"
        "    let expected = lhs.merging(rhs, uniquingKeysWith: combine)\n"
        "    var calls = 0\n"
        "    let merged = sedMerging(lhs, rhs) { a, b in calls += 1; return combine(a, b) }\n"
        "    precondition(merged == expected && calls == 10)\n"
        "    d = lhs\n"
        "    sedMerge(&d, rhs, combine)\n"
        "    precondition(d == expected && lhs.count == 30 && rhs.count == 20)\n"
        "    let success = try sedTryMerging(lhs, rhs, combine)\n"
        "    precondition(success == expected)\n"
        "    d = lhs\n"
        "    try sedTryMerge(&d, rhs, combine)\n"
        "    precondition(d == expected)\n"
        "    d = lhs\n"
        "    sedMerge(&d, lhs, combine)\n"
        "    precondition(d == lhs.merging(lhs, uniquingKeysWith: combine))\n"
        "\n"
        "    var trace: [String] = []\n"
        "    func stop(_ a: [String], _ b: [String]) throws -> [String] {\n"
        "        trace.append(b[0])\n"
        "        if trace.count == 3 { throw SedError.collision(b[0]) }\n"
        "        return combine(a, b)\n"
        "    }\n"
        "    var partial = lhs\n"
        "    do { try partial.merge(rhs, uniquingKeysWith: stop); preconditionFailure() }\n"
        "    catch SedError.collision(let s) { precondition(s == trace.last) }\n"
        "    let native = trace\n"
        "    trace.removeAll()\n"
        "    d = lhs\n"
        "    do { try sedTryMerge(&d, rhs, stop); preconditionFailure() }\n"
        "    catch SedError.collision(let s) { precondition(s == native.last) }\n"
        "    precondition(d == partial && trace == native)\n"
        "    trace.removeAll()\n"
        "    do { _ = try sedTryMerging(lhs, rhs, stop); preconditionFailure() }\n"
        "    catch SedError.collision(let s) { precondition(s == native.last) }\n"
        "    precondition(trace == native && lhs.count == 30 && rhs.count == 20)\n"
        "\n"
        "    let count = SedCount()\n"
        "    for _ in 0..<16 {\n"
        "        try sedReferences(count)\n"
        "        precondition(count.live == 0)\n"
        "    }\n"
        "    print(\"Dictionary views, merging and removal passed\")\n"
        "}\n", swift);
}

/* Unicode fixtures. */

static void test_unicode(FILE *swift) {
    fputs(
        "@_silgen_name(\"rapidc_se_string_uppercased\")\n"
        "func uUpper(_ s: String) -> String\n"
        "@_silgen_name(\"rapidc_se_string_lowercased\")\n"
        "func uLower(_ s: String) -> String\n"
        "@_silgen_name(\"rapidc_se_string_split\")\n"
        "func uSplit(_ s: String, _ sep: Character) -> [Substring]\n"
        "@_silgen_name(\"rapidc_se_string_split_options\")\n"
        "func uSplit(_ s: String, _ sep: Character, _ max: Int, _ omit: Bool) -> [Substring]\n"
        "@_silgen_name(\"rapidc_se_string_split_string\")\n"
        "func uSplitText(_ s: String, _ sep: String, _ max: Int, _ omit: Bool) -> [Substring]\n"
        "@_silgen_name(\"rapidc_se_string_trimming_characters\")\n"
        "func uTrim(_ s: String, _ set: CharacterSet) -> String\n"
        "@_silgen_name(\"rapidc_se_string_replacing_occurrences\")\n"
        "func uReplace(_ s: String, _ target: String, _ replacement: String) -> String\n"
        "@_silgen_name(\"rapidc_se_string_utf8\")\n"
        "func uBytes(_ s: String) -> String.UTF8View\n"
        "@_silgen_name(\"rapidc_se_string_unicode_scalars\")\n"
        "func uScalars(_ s: String) -> String.UnicodeScalarView\n"
        "@_silgen_name(\"rapidc_se_string_utf8_array\")\n"
        "func uByteArray(_ s: String) -> [UInt8]\n"
        "@_silgen_name(\"rapidc_se_string_unicode_scalars_array\")\n"
        "func uScalarArray(_ s: String) -> [Unicode.Scalar]\n"
        "\n"
        "private func checkPieces(_ got: [Substring], _ expected: [Substring]) {\n"
        "    precondition(got.count == expected.count)\n"
        "    for (a, b) in zip(got, expected) {\n"
        "        precondition(a.startIndex == b.startIndex && a.endIndex == b.endIndex)\n"
        "        precondition(a.utf8.elementsEqual(b.utf8))\n"
        "    }\n"
        "}\n"
        "\n", swift);
    fputs(
        "func testUnicode() throws {\n"
        "    let family = \"👩‍👩‍👧‍👦\"\n"
        "    let seed = \"ßΣİ🇯🇵::e\\u{301}:\\(family)é::\"\n"
        "    let cases = [\"\", \":\", \"::::::\", \"abc\", \"\\u{0}\\r\\nA\\r\\n\\u{10ffff}\", seed,\n"
        "                 \"  \\tक्ष 中 한글\\n \", family + family, String(repeating: seed, count: 21),\n"
        "                 NSMutableString(string: seed + seed) as String,\n"
        "                 String(decoding: [0xf0, 0x80, 0x3a, 0xff], as: UTF8.self)]\n"
        "    let separators: [Character] = [\":\", \"é\", Character(family), \"\\r\\n\", \"\\u{0}\"]\n"
        "    let sets: [CharacterSet] = [.whitespacesAndNewlines, .letters, .init(charactersIn: \"é:\" + family)]\n"
        "    for s in cases {\n"
        "        precondition(uUpper(s).utf8.elementsEqual(s.uppercased().utf8))\n"
        "        precondition(uLower(s).utf8.elementsEqual(s.lowercased().utf8))\n"
        "        precondition(uBytes(s).elementsEqual(s.utf8))\n"
        "        precondition(uScalars(s).elementsEqual(s.unicodeScalars))\n"
        "        precondition(uByteArray(s) == Array(s.utf8))\n"
        "        precondition(uScalarArray(s) == Array(s.unicodeScalars))\n"
        "        for set in sets {\n"
        "            precondition(uTrim(s, set).utf8.elementsEqual(s.trimmingCharacters(in: set).utf8))\n"
        "        }\n"
        "        for (key, value) in [(\"é\", family), (\"::\", \"\"), (family, seed), (\"\", \"a\")] {\n"
        "            let expected = s.replacingOccurrences(of: key, with: value)\n"
        "            precondition(uReplace(s, key, value).utf8.elementsEqual(expected.utf8))\n"
        "        }\n"
        "        for sep in separators { checkPieces(uSplit(s, sep), s.split(separator: sep)) }\n"
        "        for limit in [0, 1, 2, Int.max] {\n"
        "            for omit in [true, false] {\n"
        "                for sep in separators {\n"
        "                    checkPieces(uSplit(s, sep, limit, omit),\n"
        "                        s.split(separator: sep, maxSplits: limit, omittingEmptySubsequences: omit))\n"
        "                }\n"
        "                for sep in [\"::\", \"\", \"é:\", family + \"é\"] {\n"
        "                    checkPieces(uSplitText(s, sep, limit, omit),\n"
        "                        s.split(separator: sep, maxSplits: limit, omittingEmptySubsequences: omit))\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "\n"
        "    // Each result must survive mutation and destruction of the original storage.\n"
        "    var s = String(repeating: seed, count: 23)\n"
        "    let bytes = uBytes(s)\n"
        "    s.append(\"!\")\n"
        "    let scalars = uScalars(s)\n"
        "    s.append(\"?\")\n"
        "    let pieces = uSplitText(s, \"::\", 3, false)\n"
        "    s.removeAll()\n"
        "    let original = String(repeating: seed, count: 23)\n"
        "    precondition(bytes.elementsEqual(original.utf8))\n"
        "    precondition(scalars.elementsEqual((original + \"!\").unicodeScalars))\n"
        "    checkPieces(pieces, (original + \"!?\").split(separator: \"::\", maxSplits: 3, omittingEmptySubsequences: false))\n"
        "}\n"
        "\n", swift);
}

/* Driver. */
static int code_section(MeBuilder *m) {
    me_init(m);
    int text = me_sec(m, "__TEXT", "__text", 2,
                      S_REGULAR | S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    assert(text >= 0);
    return text;
}

static void check_validation(void) {
    MeBuilder m;
    int text = code_section(&m);
    assert(!se_emit_all(NULL, text, "_bad"));
    assert(!se_emit_all(&m, text, NULL));
    assert(!se_emit(&m, text, NULL, SE_ARRAY_INSERT));
    assert(!se_emit(&m, text, "_bad", (SeOp)-1));
    assert(!se_emit(&m, text, "_bad", SE_COUNT));
    assert(!se_emit(&m, -1, "_bad", SE_ARRAY_INSERT));
    assert(!m.nsyms && !m.secs[text].len && !m.noptions);
    assert(se_emit(&m, text, "_rapidc_separate", SE_ARRAY_REMOVE_AT));
    int sym = me_find_sym(&m, "_rapidc_separate");
    assert(sym >= 0 && m.syms[sym].is_ext && !m.syms[sym].is_weak_def &&
           !m.syms[sym].is_private_ext);
    assert(se_emit(&m, text, "_strong_string_unicode_scalars_array", SE_STRING_UNICODE_SCALARS_ARRAY));
    size_t bytes = m.secs[text].len, count = m.nsyms;
    assert(!se_emit_all(&m, text, "_strong_"));
    assert(m.secs[text].len == bytes && m.nsyms == count && !m.noptions);
    me_fail(&m, "test failure");
    assert(!se_emit(&m, text, "_bad", SE_STRING_SPLIT_STRING));
    assert(!se_emit_all(&m, text, "_bad_"));
    assert(m.secs[text].len == bytes && m.nsyms == count && !m.noptions);
    me_free(&m);
}

static void helper_name(char *name, size_t capacity, int i) {
    const char *suffix = se_name((SeOp)i);
    assert(suffix && *suffix);
    int len = snprintf(name, capacity, "_rapidc_se_%s", suffix);
    assert(len > 0 && (size_t)len < capacity);
}

/* Return the actual addresses resolved from two independent objects. One
 * references helpers before definition, the other after definition. */
static void probe(MeBuilder *m, int text, const char *symbol) {
    assert(me_def_here(m, symbol, text, true, false, false) >= 0);
    for (int i = 0; i < SE_COUNT; ++i) {
        char name[128];
        helper_name(name, sizeof(name), i);
        me_emit_adr_sym(m, text, 9, name);
        me_emit_u32(m, text, me_str_x_imm(9, 0, (size_t)i * 8));
    }
    me_emit_u32(m, text, 0xd65f03c0u);
}

static void emit_unit(const char *path, bool first, bool cross) {
    MeBuilder m;
    int text = code_section(&m);
    if (first) probe(&m, text, "_probeFirst");
    assert(se_emit_all(&m, text, "_rapidc_se_"));
    assert(m.subsections_via_symbols);
    size_t bytes = m.secs[text].len, symbols = m.nsyms;
    assert(!se_emit_all(&m, text, "_rapidc_se_"));
    assert(!se_emit(&m, text, "_rapidc_se_array_insert", SE_ARRAY_INSERT));
    assert(bytes == m.secs[text].len && symbols == m.nsyms);
    for (int i = 0; i < SE_COUNT; ++i) {
        char name[128];
        helper_name(name, sizeof(name), i);
        int idx = me_find_sym(&m, name);
        assert(idx >= 0);
        const MeSym *sym = &m.syms[idx];
        assert(sym->sec_idx == text && sym->sec_off < bytes && !(sym->sec_off & 3));
        assert(sym->is_ext && sym->is_private_ext && sym->is_weak_def);
    }
    if (!first) probe(&m, text, "_probeSecond");
    assert(me_ok(&m));
    assert(me_write_obj_plat(&m, path, cross ? PLATFORM_IOS : PLATFORM_MACOS,
                             cross ? 0x110000 : 0x0e0000, 0x1b0300));
    me_free(&m);
}

/* Build with compiler/stdlib_emit.c. --emit-only and --cross-link
 * leave the test sources and the two objects in the current directory. */
int main(int argc, char **argv) {
    bool cross = argc == 2 && !strcmp(argv[1], "--cross-link");
    bool emit_only = cross || (argc == 2 && !strcmp(argv[1], "--emit-only"));
    assert(argc == 1 || emit_only);
    char dir[] = "stdlib-v2.XXXXXX";
    if (!emit_only) assert(mkdtemp(dir) && chdir(dir) == 0);
    check_validation();
    emit_unit("First.o", true, cross);
    emit_unit("Second.o", false, cross);
    FILE *swift = fopen("Client.swift", "w");
    assert(swift && fprintf(swift, "import Foundation\nlet helperCount = %d\n", SE_COUNT) > 0);
    test_editing(swift);
    test_transforms(swift);
    test_dictionary(swift);
    test_unicode(swift);
    fputs(
        "@_silgen_name(\"probeFirst\") func probeFirst(_ out: UnsafeMutablePointer<UInt>)\n"
        "@_silgen_name(\"probeSecond\") func probeSecond(_ out: UnsafeMutablePointer<UInt>)\n"
        "\n"
        "@main struct Client {\n"
        "    static func main() throws {\n"
        "        var a = [UInt](repeating: 0, count: helperCount)\n"
        "        var b = a\n"
        "        probeFirst(&a)\n"
        "        probeSecond(&b)\n"
        "        precondition(a == b && !a.contains(0))\n"
        "        try testEditing()\n"
        "        try testTransforms()\n"
        "        try testDictionary()\n"
        "        try testUnicode()\n"
        "\n"
        "        let words = txMap(uSplitText(\" One, TWO,three, one \", \",\", .max, true)) {\n"
        "            uLower(uTrim(String($0), .whitespaces))\n"
        "        }\n"
        "        var counts: [String: Int] = [:]\n"
        "        for word in words { sedMerge(&counts, [word: 1], +) }\n"
        "        precondition(sedRemove(&counts, \"one\") == 2)\n"
        "        var keys = sedKeyArray(counts)\n"
        "        editSort(&keys)\n"
        "        precondition(keys == [\"three\", \"two\"])\n"
        "        print(\"Generic collections and Unicode passed with\", helperCount, \"coalesced helpers\")\n"
        "    }\n"
        "}\n", swift);
    assert(!ferror(swift) && !fclose(swift));
    if (emit_only) return 0;
    assert(system("timeout 5 swiftc -swift-version 6 -warnings-as-errors -parse-as-library "
                  "Client.swift First.o Second.o -o client") == 0);
    assert(system("timeout 5 ./client") == 0);
    assert(!remove("Client.swift") && !remove("First.o") && !remove("Second.o") && !remove("client"));
    assert(!chdir("..") && !rmdir(dir));
    return 0;
}
