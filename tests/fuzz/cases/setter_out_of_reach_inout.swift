// fuzz: error
func grow(_ x: inout [String]) { x.append("b") }
func run() { grow(&names); names.append("a") }
//// b.swift
nonisolated(unsafe) fileprivate(set) var names: [String] = []
