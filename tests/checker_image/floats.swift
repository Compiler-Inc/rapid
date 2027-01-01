import Foundation

struct Q { var d: Double }
struct Box<T> { var v: T }
struct S {
    static let k: CGFloat = 1
    var d: Double, g: CGFloat, q: Q, p: CGSize
    func f() -> Double { 1 }
    func gen<T>(_ a: T) -> T { a }
    func one(_ a: CGFloat) -> CGFloat { a }
    func over(_ a: CGFloat) -> CGFloat { a }
    func over(_ a: Int) -> Int { a }
}
func fd() -> Double { 1 }
func fg() -> CGFloat { 1 }
func one(_ a: CGFloat) -> CGFloat { a }
func gen<T>(_ a: T) -> T { a }
func over(_ a: CGFloat) -> CGFloat { a }
func over(_ a: Int) -> Int { a }
func mixed<T>(_ a: T) -> CGFloat { 1 }

let g: CGFloat = 1, h: CGFloat = 2, d: Double = 3, e: Double = 4
let s = S(d: 1, g: 1, q: Q(d: 1), p: CGSize())
let ad: [Double] = [1], ag: [CGFloat] = [1], od: Double? = 1, og: CGFloat? = 1

let v0 = g + (d + 3)
let v1 = (d + 3) + (g + 1)
let v2 = g + -(d + 3)
let v3 = d + (g + 3 + h)
let v4 = (3 - d) + g
let v5 = 3 + g - d
let v6 = d + (g - 3)
let v7 = g + h - (d + 3)
let v8 = (g * 1) + (d * 3)
let v9 = -g + (d * 3)
let v10 = (g * h) + (d * 3)
let v11 = g + (3 / d)
let v12 = g + d / 3
let v13 = g + (d / (e / 3))
let v14 = (d / 3) + g / e
let v15 = (d + e) - g
let v16 = g - 3 + d
let v17 = (g + h) - d
let v18 = (d - 3) - g
let v19 = g - (d - 3.0)
let v20 = g - (d - 3 - 2)
let v21 = g - (d - 3) - h
let v22 = g - (d * e)
let v23 = d - 3 * g
let v24 = (g * 3) - d
let v25 = g - (d / 3)
let v26 = (d / 3) - (g / 1)
let v27 = g - -(d / 3)
let v28 = d - (g / 3 - h)
let v29 = (3 + d) * g
let v30 = 3 * g + d
let v31 = d * (g + 3)
let v32 = g * h + (d * 3)
let v33 = (g - 1) * (d - 3)
let v34 = -g * (d - 3)
let v35 = (g - h) * (d - 3)
let v36 = g * (3 * d)
let v37 = g * d * 3
let v38 = g * (d * (e * 3))
let v39 = (d * 3) * g * e
let v40 = (d / e) * g
let v41 = g * 3 / d
let v42 = (g / h) * d
let v43 = (d + 3) / g
let v44 = g / (d + 3.0)
let v45 = g / (d + 3 + 2)
let v46 = g / (d + 3) / h
let v47 = g / (d - e)
let v48 = d / 3 - g
let v49 = (g - 3) / d
let v50 = g / (d * 3)
let v51 = (d * 3) / (g * 1)
let v52 = g / -(d * 3)
let v53 = d / (g * 3 / h)
let v54 = (3 / d) / g
let v55 = 3 / g / d
let v56 = d / (g / 3)
let v57 = g / h / (d / 3)
let v58 = g * (d + 3)
let v59 = g + d
let v60 = g * (s.d + 3)
let v61 = (s.d + 3) / g
let v62 = g + s.d
let v63 = g * (fd() + 3)
let v64 = (fd() + 3) / g
let v65 = g + fd()
let v66 = g * (ad[0] + 3)
let v67 = (ad[0] + 3) / g
let v68 = g + ad[0]
let v69 = g * (Double(3) + 3)
let v70 = (Double(3) + 3) / g
let v71 = g + Double(3)
let v72 = g * ((d as Double) + 3)
let v73 = ((d as Double) + 3) / g
let v74 = g + (d as Double)
let v75 = g * (od! + 3)
let v76 = (od! + 3) / g
let v77 = g + od!
let v78 = g * (-d + 3)
let v79 = (-d + 3) / g
let v80 = g + -d
let v81 = g * ((true ? d : 1) + 3)
let v82 = ((true ? d : 1) + 3) / g
let v83 = g + (true ? d : 1)
let v84 = g * ((true ? d : e) + 3)
let v85 = ((true ? d : e) + 3) / g
let v86 = g + (true ? d : e)
let v87 = g * (abs(d) + 3)
let v88 = (abs(d) + 3) / g
let v89 = g + abs(d)
let v90 = g * (s.f() + 3)
let v91 = (s.f() + 3) / g
let v92 = g + s.f()
let v93 = g * (s.q.d + 3)
let v94 = (s.q.d + 3) / g
let v95 = g + s.q.d
let v96 = g * (3.0 + 3)
let v97 = (3.0 + 3) / g
let v98 = g + 3.0
let v99 = g * ((2 * 3) + 3)
let v100 = ((2 * 3) + 3) / g
let v101 = g + (2 * 3)
let v102 = g * (max(d, e) + 3)
let v103 = (max(d, e) + 3) / g
let v104 = g + max(d, e)
let v105 = g * ((od ?? 1) + 3)
let v106 = ((od ?? 1) + 3) / g
let v107 = g + (od ?? 1)
let v108 = s.g * (d + 3)
let v109 = (d + 3) / s.g
let v110 = s.g + d
let v111 = fg() * (d + 3)
let v112 = (d + 3) / fg()
let v113 = fg() + d
let v114 = ag[0] * (d + 3)
let v115 = (d + 3) / ag[0]
let v116 = ag[0] + d
let v117 = CGFloat(3) * (d + 3)
let v118 = (d + 3) / CGFloat(3)
let v119 = CGFloat(3) + d
let v120 = (g as CGFloat) * (d + 3)
let v121 = (d + 3) / (g as CGFloat)
let v122 = (g as CGFloat) + d
let v123 = og! * (d + 3)
let v124 = (d + 3) / og!
let v125 = og! + d
let v126 = -g * (d + 3)
let v127 = (d + 3) / -g
let v128 = -g + d
let v129 = (true ? g : 1) * (d + 3)
let v130 = (d + 3) / (true ? g : 1)
let v131 = (true ? g : 1) + d
let v132 = abs(g) * (d + 3)
let v133 = (d + 3) / abs(g)
let v134 = abs(g) + d
let v135 = s.p.width + d
let v136 = max(g, 1) * (d + 3)
let v137 = (d + 3) / max(g, 1)
let v138 = max(g, 1) + d
let v139 = (og ?? 1) * (d + 3)
let v140 = (d + 3) / (og ?? 1)
let v141 = (og ?? 1) + d
let v142 = (d - 3) / abs(g)
let v143 = sqrt(g) * (d + 3)
let v144 = (d - 3) / sqrt(g)
let v145 = sqrt(g) + d
let v146 = max(g, g) * (d + 3)
let v147 = (d - 3) / max(g, g)
let v148 = max(g, g) + d
let v149 = one(g) * (d + 3)
let v150 = (d - 3) / one(g)
let v151 = one(g) + d
let v152 = gen(g) * (d + 3)
let v153 = (d - 3) / gen(g)
let v154 = gen(g) + d
let v155 = over(g) * (d + 3)
let v156 = (d - 3) / over(g)
let v157 = over(g) + d
let v158 = (d - 3) / fg()
let v159 = pow(g, 2) * (d + 3)
let v160 = (d - 3) / pow(g, 2)
let v161 = pow(g, 2) + d
let v162 = floor(g) * (d + 3)
let v163 = (d - 3) / floor(g)
let v164 = floor(g) + d
let v165 = (d - 3) / s.gen(g)
let v166 = s.gen(g) + d
let v167 = s.over(g) * (d + 3)
let v168 = (d - 3) / s.over(g)
let v169 = s.over(g) + d
let v170 = s.one(g) * (d + 3)
let v171 = (d - 3) / s.one(g)
let v172 = s.one(g) + d
let v173 = CGFloat(g) * (d + 3)
let v174 = (d - 3) / CGFloat(g)
let v175 = CGFloat(g) + d
let v176 = (d - 3) / Box(v: g).v
let v177 = Box(v: g).v + d
let v178 = g.rounded() * (d + 3)
let v179 = (d - 3) / g.rounded()
let v180 = g.rounded() + d
let v181 = g.squareRoot() * (d + 3)
let v182 = (d - 3) / g.squareRoot()
let v183 = g.squareRoot() + d
let v184 = ag.max()! * (d + 3)
let v185 = (d - 3) / ag.max()!
let v186 = ag.max()! + d
let v187 = ag.reduce(0, +) * (d + 3)
let v188 = min(g, h) * (d + 3)
let v189 = (d - 3) / min(g, h)
let v190 = min(g, h) + d
let v191 = CGFloat.pi * (d + 3)
let v192 = (d - 3) / CGFloat.pi
let v193 = CGFloat.pi + d
let v194 = S.k * (d + 3)
let v195 = (d - 3) / S.k
let v196 = S.k + d
let v197 = hypot(g, h) * (d + 3)
let v198 = (d - 3) / hypot(g, h)
let v199 = hypot(g, h) + d
let v200 = mixed(g) * (d + 3)
let v201 = (d - 3) / mixed(g)
let v202 = mixed(g) + d
