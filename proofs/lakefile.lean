import Lake
open Lake DSL

package rapid_proofs where
  leanOptions := #[
    ⟨`autoImplicit, false⟩
  ]

@[default_target]
lean_lib RapidProofs where
  srcDir := "."
