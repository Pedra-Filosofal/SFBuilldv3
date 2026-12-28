-- Model the checks in src/core.inc. Digest values matter only through equality.
namespace SFBuild

structure Evidence where
  complete : Bool
  present : Bool
  action : Nat
  product : Nat

inductive Result where
  | error | pending | reused
  deriving DecidableEq

def decideReuse (now old : Evidence) : Result :=
  if !now.complete then .error
  else if !old.complete || !old.present then .pending
  else if now.action != old.action then .pending
  else if !now.present then .pending
  else if now.product != old.product then .pending
  else .reused

def Matches (now old : Evidence) : Prop :=
  now.complete ∧ old.complete ∧ old.present ∧ now.action = old.action ∧
  now.present ∧ now.product = old.product

theorem reuse_iff (now old : Evidence) :
    decideReuse now old = .reused ↔ Matches now old := by
  simp [decideReuse, Matches]
  grind

abbrev Output := Evidence × Evidence

def accept (completed fenced stable : Bool) (outputs : List Output) : Bool :=
  completed && fenced && stable && !outputs.isEmpty &&
    outputs.all (fun p => decide (decideReuse p.1 p.2 = .reused))

theorem accept_iff (completed fenced stable : Bool) (outputs : List Output) :
    accept completed fenced stable outputs ↔
    completed ∧ fenced ∧ stable ∧ outputs ≠ [] ∧ ∀ p ∈ outputs, Matches p.1 p.2 := by
  simp [accept, reuse_iff, and_assoc]

end SFBuild
