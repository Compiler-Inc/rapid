func moreClosures() { let o: Int? = 3
let a: Int? = pl("lit") { 1 }; let b: Double? = pl("dlit") { 1 }; let c: Int? = pl("bin") { 1 + 2 }; let d: Int? = pl("opt") { o }; let e: Int?? = pl("optopt") { o }
let f: Int? = pl("two") { let q = 4; return q }; let g: Int? = pl("tern") { o == nil ? 1 : 2 }; let h: Int? = pl("ternnil") { o == nil ? nil : 2 }; let i: Int? = pl("coal") { o ?? 2 }
let j: Base = pl("two cls") { let q = Sub(); return q }; let k: Base = pl("tern cls") { o == nil ? Sub() : Sub() }; let l: Base? = pl("if") { if o == nil { return Sub() }; return Sub() }
let m: Base = pl("paren") { (Sub()) }; let p: Base = pl("member") { Sub.s }; let q: String? = pl("interp") { "a\(1)" }
_ = (a,b,c,d,e,f,g,h,i,j,k,l,m,p,q) }

