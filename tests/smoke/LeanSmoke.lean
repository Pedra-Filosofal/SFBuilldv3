-- Smoke test: the installed Lean toolchain checks proofs and evaluates code.
theorem add_zero_smoke (n : Nat) : n + 0 = n := Nat.add_zero n
#eval 2 + 2
#check add_zero_smoke
